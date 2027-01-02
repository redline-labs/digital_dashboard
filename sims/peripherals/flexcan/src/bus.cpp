// The attempts on the wire, one after the other, and what follows from them: retransmission and fault confinement.
#include <algorithm>
#include <utility>

#include "common/model_gap.h"
#include "common/time.h"
#include "flexcan/flexcan.h"
#include "confinement.h"
#include "message_buffer.h"

namespace sim::peripherals {

using namespace flexcan;
using common::BusErrorKind;
using common::BusFault;
using common::CanSenderQueue;
using common::CanTransmitter;

namespace {

// Measured: TIMER is taken this long after the start of frame.
constexpr uint64_t kStampBits = 2;
// Measured: while a frame is on the bus the next one is chosen this long before its CRC field, among the requests made
// by then, and moves out at the end of its ACK delimiter.
constexpr uint64_t kChoiceBitsBeforeCrcField = 2;

constexpr uint64_t kDestroyedFrameBits = 23;  // the error flags, the delimiter and the intermission
constexpr uint64_t kDominantFaultStartBit = 20;  // a short during our frame begins this far in, in the data field

// The keys of the other transmitters: a frame id as it is (extended: with the bit 29), or a node by its place on the bus.
constexpr uint32_t kExtendedIdKey = 0x20000000;
constexpr uint32_t kNodeKey = 0x40000000;
constexpr uint32_t kEcuKey = 0x60000000;  // + the node's place << 16 + the ECU
constexpr unsigned kEcuNodeShift = 16;

struct ErrorBits {
    uint32_t transmitting;
    uint32_t receiving;
};
constexpr ErrorBits detected_as(BusErrorKind kind) {
    switch (kind) {
        case BusErrorKind::Bit:
            return {esr::kBit1Error, esr::kStuffError};
        case BusErrorKind::Stuff:
            return {esr::kStuffError, esr::kStuffError};
        case BusErrorKind::Form:
            return {esr::kFormError, esr::kFormError};
        case BusErrorKind::Crc:
            return {esr::kFormError, esr::kCrcError};
    }
    return {};
}

}  // namespace

// ---- events

// The earliest of what is planned. Of those due at one time the first in this list goes first.
FlexCan::Next FlexCan::next() const {
    Next first;
    const auto consider = [&first](Event event, uint64_t time, size_t fault = 0) {
        if (time < first.time) {
            first = Next{time, event, fault};
        }
    };
    consider(Event::StuckCells, cells_change_at_);
    const uint64_t valid_time = completion_due() ? state_.attempt_valid : kNever;
    // (a held move-in due with the frame's validity is that event's: store)
    consider(Event::MoveIn, state_.move_in_at == valid_time ? kNever : state_.move_in_at);
    consider(Event::OwnReception, own_reception_time());
    consider(Event::FrameValid, valid_time);
    consider(Event::AttemptEnd, state_.attempt != Attempt::None ? state_.attempt_end : kNever);
    consider(Event::Recovery, recovery_time());
    consider(Event::FaultBoundary,
             state_.next_boundary < boundaries_.size() ? boundaries_[state_.next_boundary].time : kNever);
    for (size_t i = 0; i < wire_faults_.size(); ++i) {
        consider(Event::ErrorFlag, state_.next_error_flag[i], i);
    }
    consider(Event::SoftReset, soft_reset_due_time());
    consider(Event::Freeze, freeze_due_time());
    consider(Event::Disable, disable_due_time());
    consider(Event::MoveOut, state_.next_copy_at);
    consider(Event::OwnStart, own_start_time());
    consider(Event::SuspendEnd, suspend_end_time());
    return first;
}

void FlexCan::run(const Next& due) {
    const uint64_t t = due.time;
    switch (due.event) {
        case Event::StuckCells:
            update_stuck_cells(t);
            break;
        case Event::MoveIn:
            complete_move_in(t);
            break;
        case Event::OwnReception:
            state_.own_received = true;
            receive_own(state_.tx_frame, state_.attempt_stamp, t);
            break;
        case Event::FrameValid:
            complete();
            break;
        case Event::AttemptEnd:
            finish(t);
            if (disable_due_time() <= t) {  // (granted before the next frame may start)
                enter_disable(t);
            }
            break;
        case Event::Recovery:
            recover();
            break;
        case Event::FaultBoundary:
            fault_boundary(t);
            break;
        case Event::ErrorFlag:
            error_flag(t, due.fault);
            break;
        case Event::SoftReset:
            soft_reset(t);
            break;
        case Event::Freeze:
            enter_freeze(t);
            break;
        case Event::Disable:
            enter_disable(t);
            break;
        case Event::MoveOut:
            move_out_next();
            break;
        case Event::OwnStart:
            state_.own_start_at = 0;
            break;
        case Event::SuspendEnd:
            break;  // (try_start ends it)
    }
    try_start(t);
}

void FlexCan::run_to(uint64_t t) {
    for (Next due = next(); due.time <= t; due = next()) {
        run(due);
    }
    try_start(t);
    state_.next_event = next().time;
}

// Is there anything on the bus or waiting for it?
bool FlexCan::timed(uint64_t t) const {
    return state_.attempt != Attempt::None || !rx_queue_.empty() || state_.tx_pending || active_wire_fault(t);
}

// Is the frame on the bus heading for validity, not served yet?
bool FlexCan::completion_due() const {
    return state_.attempt != Attempt::None && state_.attempt_outcome == Outcome::Ok && !state_.attempt_completed;
}

// Our frame reaches our own receive buffers as another node's would, a bit before it is valid for its transmitter.
uint64_t FlexCan::own_reception_time() const {
    const bool due = state_.attempt == Attempt::Own && completion_due() && !state_.own_received;
    return due ? state_.attempt_valid - bit_ticks_ : kNever;
}

uint64_t FlexCan::own_start_time() const {
    const bool planned = state_.attempt == Attempt::None && state_.next_copied && state_.own_start_at != 0;
    return planned ? state_.own_start_at : kNever;
}

uint64_t FlexCan::suspend_end_time() const {
    const bool waiting = state_.own_suspend_until != 0 && state_.attempt == Attempt::None && state_.tx_pending;
    return waiting ? state_.own_suspend_until : kNever;
}

// ---- an attempt

// The next frame on the bus at t, if it is free, with its outcome planned.
void FlexCan::try_start(uint64_t t) {
    if (state_.own_suspend_until != 0 && t >= state_.own_suspend_until) {
        state_.own_suspend_until = 0;
    }
    if (state_.attempt != Attempt::None || !timed(t) || dominant(t)) {
        return;
    }
    if (loop_back()) {  // (frames that arrived before it: the RX pin is ignored)
        drop_queue();
    }
    if (state_.next_copy_at <= t) {
        move_out_next();
    }

    bool own_ready = false;
    if (state_.tx_pending && running() && state_.own_suspend_until == 0) {
        if (listen_only()) {
            state_.tx_pending = false;  // (a write of CR asks again)
        } else if (state_.next_copied) {
            own_ready = t >= state_.own_start_at;
        } else if (state_.next_copy_at == kNever) {
            if (pick_tx()) {
                plan_idle_request(t);
            } else {
                state_.tx_pending = false;
            }
        }
    }

    // arbitration: among the queued frames the first of equal ones, against them our own
    const auto winner = next_peer_frame();
    const bool any_queued = winner != rx_queue_.end();
    const bool own_sends =
        own_ready && (!any_queued || arbitration_key(state_.next_frame) <= arbitration_key(winner->frame));
    if (!own_sends && !any_queued) {
        return;
    }
    const WireFault* lone = alone(t);
    if (any_queued && lone != nullptr && !acknowledges_peer(lone->bit_ticks)) {
        // (a request of ours tries within the other node's frame)
        start_unacknowledged(t, size_t(winner - rx_queue_.begin()));
        return;
    }

    const Frame frame = own_sends ? state_.next_frame : winner->frame;
    const FrameBits bits = frame_bits(frame);
    state_.attempt_from_idle = own_sends && t > state_.attempt_end;
    state_.attempt_start = t;
    state_.attempt_stamp = timer_value(t + kStampBits * bit_ticks_);
    state_.attempt_match = t + bits.to_crc_field * bit_ticks_;
    state_.attempt_valid = t + (own_sends ? bits.valid_for_transmitter() : bits.valid_for_receiver()) * bit_ticks_;
    state_.attempt_end = t + bits.total() * bit_ticks_;
    state_.attempt_completed = false;
    state_.own_received = false;
    state_.attempt_outcome = Outcome::Ok;
    state_.attempt_esr = 0;
    state_.attempt_tec = state_.tec;
    state_.attempt_rec = state_.rec;

    const WireFault* fault = loop_back() ? nullptr : active_wire_fault(t);
    const auto faulted = [fault](BusFault::Mode mode) { return fault != nullptr && fault->mode == mode; };
    if (own_sends) {
        // it moved out before: what the CPU wrote into its buffer since does not change it
        state_.attempt = Attempt::Own;
        state_.attempt_mb = state_.next_mb;
        state_.attempt_mb_deactivated = state_.next_deactivated;
        state_.next_copied = false;
        state_.next_deactivated = false;
        state_.tx_frame = frame;

        if (not_driven() || faulted(BusFault::Mode::Recessive)) {
            plan_bit0_climb(t);
        } else if (faulted(BusFault::Mode::Open) || (lone != nullptr && rate_mismatch(lone->bit_ticks) != 0)) {
            // nobody acknowledges; a passive transmitter does not count that (CAN 2.0B rule 3, exception 1)
            state_.attempt_outcome = Outcome::AckError;
            state_.attempt_esr = esr::kAckError;
            if (!is_passive(state_.tec, state_.rec)) {
                state_.attempt_tec = state_.tec + kErrorStep;
            }
            state_.attempt_end = t + (bits.to_ack_delimiter + kErrorFrameBits) * bit_ticks_;
            suspend_after_own_frame(state_.attempt_end, state_.attempt_tec, state_.rec);
        } else if (faulted(BusFault::Mode::Dominant)) {
            const uint64_t since = t + kDominantFaultStartBit * bit_ticks_;
            state_.dominant_since[size_t(fault - wire_faults_.data())] = since;
            stuck_dominant(since);
        }
    } else {
        // the bus carries it whatever the module does; if it is stopped it does not see it, even should it run again
        // before the frame's end
        state_.attempt = Attempt::Peer;
        peer_frame_ = *winner;
        rx_queue_.erase(winner);
        state_.attempt_unseen = mcr().stopped();

        // measured: a frame waiting in the serial message buffer gets this frame's time stamp
        if (state_.locked_mb != kNoBuffer && state_.smb_valid && !state_.attempt_unseen) {
            state_.smb_stamp = state_.attempt_stamp;
        }
        if (mcr().wake_detecting()) {
            state_.latched_esr |= esr::kWakeInterrupt;  // (measured: the module stays disabled)
            update_irq();
        }
    }

    // our next one, unless it moved out already and lost to this frame
    if (state_.attempt_outcome == Outcome::Ok && !state_.next_copied && state_.next_copy_at == kNever) {
        state_.next_choice_before = state_.attempt_match - kChoiceBitsBeforeCrcField * bit_ticks_;
        state_.next_copy_at = t + bits.to_ack_delimiter * bit_ticks_;
        state_.own_start_at = 0;
    }
    if (faulted(BusFault::Mode::Disturb)) {
        destroy(t + bit_ticks_, fault->error);
    }
}

// The queued frame that wins the arbitration among them. A node that sends in order offers only its oldest.
std::deque<FlexCan::QueuedFrame>::const_iterator FlexCan::next_peer_frame() const {
    const auto offered = [this](std::deque<QueuedFrame>::const_iterator q) {
        return q->sender != CanSenderQueue::InOrder ||
               std::ranges::none_of(rx_queue_.begin(), q, [q](const QueuedFrame& earlier) {
                   return earlier.transmitter == q->transmitter;
               });
    };
    auto winner = rx_queue_.end();
    for (auto q = rx_queue_.begin(); q != rx_queue_.end(); ++q) {
        if (offered(q) && (winner == rx_queue_.end() || arbitration_key(q->frame) < arbitration_key(winner->frame))) {
            winner = q;
        }
    }
    return winner;
}

// An error flag or a disturbance destroys the frame on the bus at `at`.
void FlexCan::destroy(uint64_t at, BusErrorKind kind) {
    if (!completion_due()) {
        return;  // failing or valid already (an error in the intermission is an overload: not modelled)
    }
    const ErrorBits errors = detected_as(kind);
    state_.attempt_outcome = Outcome::Destroyed;
    state_.attempt_end = at + kDestroyedFrameBits * bit_ticks_;
    state_.attempt_tec = state_.tec;
    state_.attempt_rec = state_.rec;
    if (state_.attempt == Attempt::Own) {
        state_.attempt_esr = errors.transmitting;
        state_.attempt_tec += kErrorStep;
        suspend_after_own_frame(state_.attempt_end, state_.attempt_tec, state_.attempt_rec);
    } else {
        state_.attempt_esr = errors.receiving;
        state_.attempt_rec += state_.rec <= kRecCap ? 1 : 0;
    }
    if (state_.next_choice_before != kNever) {
        state_.next_copy_at = kNever;  // no choice is made in a destroyed frame: finish does
        state_.next_choice_before = kNever;
    }
}

// An error-passive transmitter waits before its next frame; the other nodes need not.
void FlexCan::suspend_after_own_frame(uint64_t bus_free, uint32_t tec, uint32_t rec) {
    state_.own_suspend_until = is_passive(tec, rec) ? bus_free + kSuspendBits * bit_ticks_ : 0;
}

// The frame is valid: our buffer is served, or another node's frame moves in. The bus is busy a little longer.
void FlexCan::complete() {
    state_.attempt_completed = true;
    if (state_.attempt == Attempt::Own) {
        tx_ok();
        suspend_after_own_frame(state_.attempt_end, state_.tec, state_.rec);
        transmit(state_.attempt_mb, state_.tx_frame, state_.attempt_stamp, state_.attempt_valid);
        return;
    }

    PeerTransmitter& sender = peer(peer_frame_.transmitter);
    sender.tec -= sender.tec != 0 ? 1 : 0;
    if (state_.fault_state == FaultState::BusOff || !listening_to_peer() || mcr().not_receiving()) {
        statistics_.dropped++;
        return;
    }
    rx_ok();
    if (peer_frame_.frame.remote) {
        answer_remote_request(peer_frame_.frame, state_.attempt_valid);
    } else {
        store(peer_frame_.frame, state_.attempt_stamp, state_.attempt_valid, peer_frame_.sent);
    }
}

// Buffer mb's frame is valid: its CODE (RM table 22-6), time stamp and flag, unless the CPU wrote its CS word since
// the frame moved out.
void FlexCan::transmit(size_t mb, const Frame& frame, uint32_t stamp, uint64_t t) {
    statistics_.sent++;
    // Served before the frame reaches the other nodes: one that answers inside its receive() must not find the request
    // still pending, or the arbitration its answer starts would pick it again.
    if (!state_.attempt_mb_deactivated) {
        MessageBuffer buffer(regs_, mb);
        if (buffer.code() == Code::TxAnswerPending) {
            buffer.set_code(Code::TxAnswer);
        } else {
            buffer.set_code(frame.remote ? Code::RxEmpty : Code::TxInactive);
        }
        buffer.set_stamp(stamp);
        state_.flags |= uint64_t{1} << mb;
        update_irq();
    }
    if (!state_.own_received) {
        receive_own(frame, stamp, t);
    }
    if (bus_ != nullptr && !loop_back()) {
        bus_->send(*this, to_bus(frame), t);
    }
    if (on_sent) {
        on_sent({t, mb, frame});
    }
}

// The bus is free; a failed frame counts its errors, and is sent again.
void FlexCan::finish(uint64_t t) {
    if (state_.attempt_outcome == Outcome::Ok) {
        if (!state_.attempt_completed) {
            complete();
        }
        state_.attempt = Attempt::None;
        return;
    }
    if (state_.attempt_outcome == Outcome::Unacknowledged) {
        finish_unacknowledged(t);
        return;
    }

    const Attempt attempt = std::exchange(state_.attempt, Attempt::None);
    drop_next_frame();
    state_.next_copy_at = t;  // (arbitrated again, with no idle bus's delay)

    // (a frame the module did not see leaves its counters as they are)
    const bool counted = attempt == Attempt::Own || listening_to_peer();
    if (counted) {
        state_.latched_esr |= state_.attempt_esr | esr::kErrorInterrupt;
        if (!listen_only()) {
            state_.tec = std::min(state_.attempt_tec, kBusOffAbove + 1);
            state_.rec = state_.attempt_rec;
        }
    }

    if (attempt == Attempt::Own) {
        statistics_.tx_errors++;
        state_.tx_pending = true;
    } else {
        statistics_.rx_errors += counted ? 1 : 0;
        const uint32_t key = peer_frame_.transmitter;
        PeerTransmitter& sender = peer(key);
        sender.tec += kErrorStep;
        if (sender.tec > kBusOffAbove) {
            sender.tec = 0;
            sender.off_until = t + kRecoverySequences * kIntegrationBits * bit_ticks_;
            statistics_.dropped +=
                1 + std::erase_if(rx_queue_, [key](const QueuedFrame& q) { return q.transmitter == key; });
        } else {
            requeue_peer_frame();
        }
    }

    if (state_.tec > kBusOffAbove) {
        enter_bus_off(t);
    } else {
        update_fault_state();
    }
    update_irq();
}

// Another node's failed frame goes again, unless its node has one buffer per id and a newer frame in it.
void FlexCan::requeue_peer_frame() {
    const bool replaced =
        peer_frame_.sender == CanSenderQueue::OneFramePerId && std::ranges::any_of(rx_queue_, [this](const QueuedFrame& q) {
            return q.frame.same_message(peer_frame_.frame);
        });
    if (!replaced) {
        rx_queue_.push_front(peer_frame_);
    }
}

void FlexCan::drop_queue() {
    statistics_.dropped += rx_queue_.size();
    rx_queue_.clear();
}

// The other nodes' frames no longer reach the module: the waiting ones, and the one on the bus.
void FlexCan::drop_peer_frames() {
    if (state_.attempt == Attempt::Peer && !state_.attempt_completed) {
        state_.attempt = Attempt::None;
        statistics_.dropped++;
    }
    drop_queue();
}

// ---- the other nodes

// Not when the frame began while the module was stopped, nor when it is stopped now.
bool FlexCan::listening_to_peer() const {
    return !state_.attempt_unseen && !mcr().stopped();
}

uint32_t FlexCan::transmitter_key(const Frame& frame, const common::CanFrame& on_bus,
                                  const common::CanNode& from) const {
    const CanTransmitter transmitter = from.transmitter_of(on_bus);
    const uint32_t node = bus_ != nullptr ? uint32_t(std::max(0, bus_->index_of(from))) : 0;
    switch (transmitter.kind) {
        case CanTransmitter::Kind::Node:
            return kNodeKey + node;
        case CanTransmitter::Kind::Ecu:
            return kEcuKey + (node << kEcuNodeShift) + transmitter.ecu;
        case CanTransmitter::Kind::PerId:
            break;
    }
    return frame.extended ? kExtendedIdKey | frame.id : frame.id;
}

FlexCan::PeerTransmitter& FlexCan::peer(uint32_t key) {
    const auto found = std::ranges::find(peers_, key, &PeerTransmitter::key);
    return found != peers_.end() ? *found : peers_.emplace_back(PeerTransmitter{.key = key});
}

bool FlexCan::peer_bus_off(uint32_t key, uint64_t t) const {
    const auto found = std::ranges::find(peers_, key, &PeerTransmitter::key);
    return found != peers_.end() && t < found->off_until;
}

// A frame put on the bus at `now`, which may lie before the module's present: an access in the instruction that crossed
// it brought the module past it. It then starts as the bus would have had it, unless a frame began in between.
bool FlexCan::receive(const common::CanFrame& on_bus, const common::CanNode& from, uint64_t now) {
    const std::optional<Frame> frame = from_bus(on_bus);
    if (!frame) {
        static model_gap::Once<1> once;
        model_gap::warn(once, "{}: a frame no CAN 2.0 node sends (FD, an error frame, or a wide id): dropped", name());
        statistics_.dropped++;
        return false;
    }

    sync(now);
    uint64_t start = now;
    if (now < state_.present) {
        start = state_.attempt == Attempt::None ? std::max(now, std::min(state_.attempt_end, state_.present))
                                                : state_.present;
    }

    // what the module does not hear: anything in loop back, while bus off or cut off, and a node that is bus off.
    // (Alone on the wire it hears a frame in standby and while bus off too: start_unacknowledged.)
    const bool lone = alone(now) != nullptr;
    const WireFault* fault = active_wire_fault(now);
    const bool cut = (not_driven() && !lone) || (fault != nullptr && (fault->mode == BusFault::Mode::Open ||
                                                                      fault->mode == BusFault::Mode::Recessive));
    const uint32_t transmitter = transmitter_key(*frame, on_bus, from);
    const bool silent = loop_back() || dominant(now) || cut || peer_bus_off(transmitter, now);
    const bool bus_off = state_.fault_state == FaultState::BusOff && !lone;
    if (bus_off && !silent) {
        bus_off_traffic(*frame, now);
    }
    if (bus_off || silent) {
        statistics_.dropped++;
        return false;
    }

    bool replaced = false;
    if (from.sender_queue() == CanSenderQueue::OneFramePerId) {
        for (QueuedFrame& queued : rx_queue_) {
            if (queued.frame.same_message(*frame)) {
                queued.frame = *frame;
                queued.sent = now;
                replaced = true;
            }
        }
    }
    if (!replaced) {
        if (rx_queue_.size() >= kMaxQueuedFrames) {
            static model_gap::Once<1> once;
            model_gap::warn(once, 0, "{}: {} frames wait for the bus: more are dropped", name(), rx_queue_.size());
            statistics_.dropped++;
            return false;
        }
        rx_queue_.push_back({.sent = now, .frame = *frame, .transmitter = transmitter, .sender = from.sender_queue()});
    }

    try_start(start);
    if (start < state_.present) {
        run_to(state_.present);
    }
    replan();
    return true;
}

// ---- fault confinement

void FlexCan::set_fault_state(FaultState state) {
    state_.fault_state = state;
    if (on_fault_state) {
        on_fault_state(state);
    }
}

// (Bus off is left by its recovery and by a reset only.)
void FlexCan::update_fault_state() {
    const FaultState wanted =
        is_passive(state_.tec, state_.rec) ? FaultState::ErrorPassive : FaultState::ErrorActive;
    if (state_.fault_state == FaultState::BusOff || wanted == state_.fault_state) {
        return;
    }
    statistics_.passive_entries += wanted == FaultState::ErrorPassive ? 1 : 0;
    set_fault_state(wanted);
}

void FlexCan::tx_ok() {
    if (state_.tec != 0) {
        state_.tec--;
        update_fault_state();
    }
}

void FlexCan::rx_ok() {
    if (listen_only() || state_.rec == 0) {
        return;  // (listen-only: the counters are frozen)
    }
    state_.rec = state_.rec > kRecCap ? kRecCap : state_.rec - 1;  // (RM: "to a value between 119 and 127")
    update_fault_state();
}

void FlexCan::enter_bus_off(uint64_t t) {
    state_.tec = 0;
    state_.rec = 0;
    state_.bus_off_shown_from = t + bit_ticks_;
    state_.latched_esr |= esr::kBusOffInterrupt;
    state_.bus_off_sequences_done = 0;
    state_.bus_off_traffic_until = t;
    state_.own_suspend_until = 0;
    state_.recessive_since = mcr().stopped() ? kNever : t;
    state_.tx_pending = true;
    drop_queue();
    statistics_.bus_off_entries++;
    set_fault_state(FaultState::BusOff);
    update_irq();
}

void FlexCan::recover() {
    state_.tec = 0;
    state_.rec = 0;
    state_.tx_pending = true;
    set_fault_state(FaultState::ErrorActive);
}

// Bus off: the sequences of 11 recessive bits seen, which TXECTR shows. Measured: with the recovery held (BOFFREC) it
// reads 0 from the 128th on.
uint32_t FlexCan::bus_off_sequences(uint64_t t) const {
    if (state_.fault_state != FaultState::BusOff) {
        return 0;
    }
    uint64_t sequences = state_.bus_off_sequences_done;
    if (state_.recessive_since != kNever && t > state_.recessive_since) {
        sequences += recessive_sequences(state_.recessive_since, t);
    }
    if (sequences >= kRecoverySequences && control().has(Control::kHoldBusOff)) {
        return 0;
    }
    return uint32_t(std::min(sequences, kRecoverySequences));
}

// (A stuck-dominant fault's time is taken off the length; on the wire it would end the run.)
uint64_t FlexCan::recessive_sequences(uint64_t from, uint64_t to) const {
    return (to - from - dominant_overlap(from, to)) / (kIntegrationBits * bit_ticks_);
}

// A dominant bit, or the module stopping. The part sequence at the run's end does not count.
void FlexCan::end_recessive_run(uint64_t t) {
    if (state_.recessive_since != kNever && t > state_.recessive_since) {
        state_.bus_off_sequences_done += uint32_t(recessive_sequences(state_.recessive_since, t));
    }
    state_.recessive_since = kNever;
}

// Another node's frame while bus off: its dominant bits end the recessive run. From its ACK delimiter to the end of its
// intermission it is recessive, 11 bits: back-to-back traffic gives one sequence per frame.
void FlexCan::bus_off_traffic(const Frame& frame, uint64_t t) {
    const uint64_t start = std::max(t, state_.bus_off_traffic_until);
    if (recovery_time() <= start) {
        return;
    }
    const FrameBits bits = frame_bits(frame);
    state_.bus_off_traffic_until = start + bits.total() * bit_ticks_;
    if (state_.recessive_since != kNever) {
        end_recessive_run(start);
        state_.recessive_since = start + (bits.to_ack_delimiter - 1) * bit_ticks_;
    }
    replan();
}

// The 128th sequence, unless the recovery is held or the module does not count.
uint64_t FlexCan::recovery_time() const {
    if (state_.fault_state != FaultState::BusOff || control().has(Control::kHoldBusOff) ||
        state_.recessive_since == kNever) {
        return kNever;
    }
    const uint64_t done = std::min<uint64_t>(state_.bus_off_sequences_done, kRecoverySequences);
    uint64_t needed = (kRecoverySequences - done) * kIntegrationBits * bit_ticks_;
    uint64_t t = state_.recessive_since;
    for (;;) {
        const DominantTime stuck = next_dominant(t);
        if (stuck.from >= common::later(t, needed)) {
            return t + needed;
        }
        needed -= stuck.from - t;
        if (stuck.until == kNever) {
            return kNever;
        }
        t = stuck.until;
    }
}

}  // namespace sim::peripherals
