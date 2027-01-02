// What goes wrong: the wire's faults (common::BusFault) and the controller's own.
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>

#include "common/time.h"
#include "flexcan/flexcan.h"
#include "confinement.h"
#include "message_buffer.h"

namespace sim::peripherals {

using namespace flexcan;
using common::BusFault;
using common::to_ticks;

namespace {

constexpr uint64_t kBitErrorToBusOffStartBits = 14;  // the bit error, its error flag and the 14th dominant bit
constexpr uint64_t kDominantBitsPerStep = 8;         // from there every 8 dominant bits add 8 to a counter
constexpr uint64_t kErrorFlagBits = 6;

// Alone with one other node (BusFault::Mode::Alone), whose frame fails at its ACK slot unless this module acknowledges.
// The sender's error flag follows: active, it is dominant, with its delimiter and the intermission recessive after it;
// passive, the bus is recessive from the CRC delimiter through its suspend. What this module counts meanwhile was
// measured, with the other node at 500 kbit/s and the module at 250, 500 and 1000:
//  - at another rate it counts errors in every frame once it has integrated. Transmitting, a slower one climbs in TEC
//    to passive and, much more slowly, to bus off; a faster one climbs in REC past 127, its frames then unacknowledged.
//  - in standby its acknowledge reads recessive: REC + 1 while the sender's active flag covers its own, then + 8 for
//    each bit of it. A request of its own tries at a frame's start (TEC + 8), and once passive waits a frame out while
//    an active sender starts again.
constexpr uint64_t kActiveTailBits = 11;
constexpr uint64_t kPassiveTailBits = 27;
constexpr uint32_t kMismatchRxErrors = 4;  // per frame
constexpr double kSlowActiveErrorS = 50e-6;
constexpr double kSlowPassiveErrorS = 310e-6;
constexpr double kFastClimbS = 25e-6;
constexpr uint32_t kFastClimbStep = 9;
constexpr double kRateTolerance = 0.01;  // a rate further off cannot take part in the bus

// xorshift64*.
uint64_t error_seed(uint64_t seed, size_t fault) {
    const uint64_t own = seed ^ (fault + 1);
    return own != 0 ? own : 1;
}

double next_uniform(uint64_t& x) {
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    return double((x * 0x2545F4914F6CDD1D) >> 11) * 0x1p-53;
}

}  // namespace

// ---- the controller's own faults

void FlexCan::hang_soft_reset(double from_s, double until_s) {
    add_delay(ControllerFaultKind::SoftResetHang, from_s, until_s, {});
}

void FlexCan::stick_buffer_bits(double from_s, double until_s, uint32_t offset, uint32_t mask, uint32_t value) {
    offset &= ~3u;
    if (!in_buffers(offset) && !in_individual_masks(offset)) {
        throw std::invalid_argument("flexcan: no buffer or mask at the stuck bits' offset");
    }
    add_delay(ControllerFaultKind::BufferBitsStuck, from_s, until_s, {});
    controller_faults_.back().offset = offset;
    controller_faults_.back().mask = mask;
    controller_faults_.back().value = value & mask;
    update_stuck_cells(state_.present);
    replan();
}

void FlexCan::delay_disable_ack(double from_s, double until_s, Delay delay) {
    add_delay(ControllerFaultKind::DisableAckDelay, from_s, until_s, delay);
}

void FlexCan::delay_freeze_ack(double from_s, double until_s, Delay delay) {
    add_delay(ControllerFaultKind::FreezeAckDelay, from_s, until_s, delay);
}

void FlexCan::delay_soft_reset(double from_s, double until_s, Delay delay) {
    add_delay(ControllerFaultKind::SoftResetDelay, from_s, until_s, delay);
}

void FlexCan::add_delay(ControllerFaultKind kind, double from_s, double until_s, Delay delay) {
    if (!(from_s >= 0) || !(until_s >= from_s)) {
        throw std::invalid_argument("flexcan: a fault's times");
    }
    const uint64_t hz = clocks_.tick_hz;
    ControllerFault fault{.kind = kind, .from = to_ticks(from_s, hz), .until = to_ticks(until_s, hz)};
    if (delay.delay_us >= 0) {
        fault.delay = to_ticks(delay.delay_us * 1e-6, hz);
    }
    if (delay.polls >= 0) {
        fault.polls = uint32_t(delay.polls);
    }
    controller_faults_.push_back(fault);
}

const FlexCan::ControllerFault* FlexCan::controller_fault(ControllerFaultKind kind, uint64_t t) const {
    const auto found = std::ranges::find_if(controller_faults_, [kind, t](const ControllerFault& f) {
        return f.kind == kind && t >= f.from && t < f.until;
    });
    return found != controller_faults_.end() ? &*found : nullptr;
}

// When a request made at `request_at` completes, `reads` reads of MCR since: at once, unless a fault held it then. The
// fault's end completes it in any case.
uint64_t FlexCan::delayed_due(ControllerFaultKind kind, uint64_t request_at, uint32_t reads) const {
    const ControllerFault* fault = controller_fault(kind, request_at);
    if (fault == nullptr) {
        return request_at;
    }
    if (fault->polls) {
        return reads > *fault->polls ? request_at : fault->until;
    }
    return std::min(common::later(request_at, fault->delay), fault->until);
}

// The cells stuck at t, which the memory holds from now on, and when that changes next.
void FlexCan::update_stuck_cells(uint64_t t) {
    std::vector<Registers::StuckCells> cells;
    cells_change_at_ = kNever;
    for (const ControllerFault& f : controller_faults_) {
        if (f.kind != ControllerFaultKind::BufferBitsStuck || t >= f.until) {
            continue;
        }
        if (t >= f.from) {
            cells.push_back({.offset = f.offset, .mask = f.mask, .value = f.value});
        }
        cells_change_at_ = std::min(cells_change_at_, t >= f.from ? f.until : f.from);
    }
    regs_.stick(std::move(cells));
}

// ---- the transceiver

bool FlexCan::not_driven() const {
    return transceiver_off_ && !loop_back();
}

void FlexCan::set_transceiver(bool on, uint64_t now) {
    if (on == transceiver_on()) {
        return;
    }
    sync(now);
    const uint64_t t = state_.present;
    transceiver_off_ = !on;
    if (not_driven()) {
        if (alone(t) == nullptr) {
            drop_peer_frames();
        }
        if (state_.attempt == Attempt::Own && completion_due()) {
            plan_bit0_climb(t);  // (its next dominant bit reads recessive)
        }
    }
    try_start(t);
    replan();
}

// Our frame meets a bus it cannot drive from t: its start reads recessive (a bit 0 error, + 8), and so does every bit
// of the active error flag (+ 8 each). Measured: the error state follows the counter a bit late, so the flag's bit that
// starts as TEC reaches 128 is still driven. A passive flag is recessive anyway.
void FlexCan::plan_bit0_climb(uint64_t t) {
    uint32_t before = state_.tec;
    uint32_t tec = before + kErrorStep;
    uint64_t bits = 1;
    while (tec <= kBusOffAbove && !is_passive(before, state_.rec)) {
        before = tec;
        tec += kErrorStep;
        bits++;
    }
    if (tec <= kBusOffAbove) {
        bits += kErrorFrameBits;
    }
    state_.attempt_start = t;
    state_.attempt_outcome = Outcome::Bit0Error;
    state_.attempt_esr = esr::kBit0Error;
    state_.attempt_tec = tec;
    state_.attempt_rec = state_.rec;
    state_.attempt_end = t + bits * bit_ticks_;
    suspend_after_own_frame(state_.attempt_end, tec, state_.rec);
}

// ---- the wire's faults

// The list may change while the bus runs, each time as a whole and perhaps in another order. A fault that was in it
// before keeps its progress: the boundaries it passed, when its short began, its next error flag.
void FlexCan::wire_faults_changed(const std::vector<BusFault>& faults) {
    const uint64_t hz = clocks_.tick_hz;
    if (faults.size() > kMaxWireFaults) {
        throw std::invalid_argument("canbus: at most " + std::to_string(kMaxWireFaults) + " faults on a bus");
    }
    for (const BusFault& f : faults) {
        if (!(f.start_s >= 0) || !(f.end_s >= f.start_s)) {
            throw std::invalid_argument("canbus: a fault's times");
        }
        if (f.mode == BusFault::Mode::Alone && (f.bit_rate == 0 || f.bit_rate > clocks_.tick_hz)) {
            throw std::invalid_argument("canbus: a bit rate of " + std::to_string(f.bit_rate));
        }
    }

    const std::vector<WireFault> old_faults = std::exchange(wire_faults_, {});
    std::vector<Boundary> old_passed = std::exchange(boundaries_, {});
    old_passed.resize(std::min<size_t>(state_.next_boundary, old_passed.size()));
    const FaultTimes dominant_since = std::exchange(state_.dominant_since, never());
    const FaultTimes next_error_flag = std::exchange(state_.next_error_flag, never());
    const FaultTimes error_rng = std::exchange(state_.error_rng, FaultTimes{});

    std::array<bool, kMaxWireFaults> matched{};
    std::vector<Boundary> pending;
    for (const BusFault& f : faults) {
        const size_t i = wire_faults_.size();
        const WireFault& fault = wire_faults_.emplace_back(
            WireFault{.mode = f.mode,
                      .error = f.error,
                      .from = to_ticks(f.start_s, hz),
                      .until = to_ticks(f.end_s, hz),
                      .error_period = f.error_flags_per_s > 0 ? to_ticks(double(hz) / f.error_flags_per_s, 1) : kNever,
                      .bit_ticks = to_ticks(1.0 / std::max(1u, f.bit_rate), hz)});

        size_t old = 0;
        while (old < old_faults.size() && (matched[old] || old_faults[old] != fault)) {
            ++old;
        }
        const bool carried = old < old_faults.size();
        if (carried) {
            matched[old] = true;
            state_.dominant_since[i] = dominant_since[old];
            state_.next_error_flag[i] = next_error_flag[old];
            state_.error_rng[i] = error_rng[old];
        }
        for (const Boundary& b : {Boundary{fault.from, i, false}, Boundary{fault.until, i, true}}) {
            const bool passed = carried && std::ranges::any_of(old_passed, [&b, old](const Boundary& was) {
                                    return was.fault == old && was.is_end == b.is_end;
                                });
            if (b.time != kNever) {
                (passed ? boundaries_ : pending).push_back(b);
            }
        }
    }
    std::ranges::stable_sort(pending, {}, &Boundary::time);
    state_.next_boundary = uint32_t(boundaries_.size());
    boundaries_.insert(boundaries_.end(), pending.begin(), pending.end());
    replan();
}

const FlexCan::WireFault* FlexCan::active_wire_fault(uint64_t t) const {
    const auto found = std::ranges::find_if(wire_faults_, [t](const WireFault& f) { return f.active(t); });
    return found != wire_faults_.end() ? &*found : nullptr;
}

// The first time from t on that one fault holds the bus dominant; another may go on after it. (In loop back the RX pin is ignored.)
FlexCan::DominantTime FlexCan::next_dominant(uint64_t t) const {
    DominantTime first;
    for (size_t i = 0; i < wire_faults_.size() && !loop_back(); ++i) {
        const WireFault& f = wire_faults_[i];
        const uint64_t since = f.mode == BusFault::Mode::DominantRx ? f.from
                               : f.mode == BusFault::Mode::Dominant ? state_.dominant_since[i]
                                                                    : kNever;
        if (since == kNever || f.until <= std::max(since, t)) {
            continue;
        }
        const uint64_t from = std::max(since, t);
        if (from < first.from) {
            first = {from, f.until};
        }
    }
    return first;
}

bool FlexCan::dominant(uint64_t t) const {
    return next_dominant(t).from == t;
}

uint64_t FlexCan::dominant_overlap(uint64_t from, uint64_t to) const {
    uint64_t total = 0;
    for (DominantTime d = next_dominant(from); d.from < to; d = next_dominant(d.until)) {
        total += std::min(d.until, to) - d.from;
        if (d.until >= to) {
            break;
        }
    }
    return total;
}

void FlexCan::fault_boundary(uint64_t t) {
    const Boundary boundary = boundaries_[state_.next_boundary++];
    const WireFault& fault = wire_faults_[boundary.fault];
    if (boundary.is_end) {
        state_.next_error_flag[boundary.fault] = kNever;
        return;
    }
    if (loop_back() && fault.mode != BusFault::Mode::Errors) {
        return;  // (the module hears only itself)
    }

    switch (fault.mode) {
        case BusFault::Mode::Errors:
            state_.error_rng[boundary.fault] = error_seed(error_seed_, boundary.fault);
            plan_error_flag(t, boundary.fault);
            break;
        case BusFault::Mode::Disturb:
            destroy(t + bit_ticks_, fault.error);
            break;
        case BusFault::Mode::Open:
        case BusFault::Mode::Recessive:
            drop_peer_frames();
            break;
        case BusFault::Mode::DominantRx:
            drop_peer_frames();
            if (state_.attempt == Attempt::Peer) {
                state_.attempt = Attempt::None;
            }
            if (state_.attempt == Attempt::Own && !state_.attempt_completed) {
                stuck_dominant(t);
            } else if (running()) {
                // the sixth dominant bit is a stuff error (+ 1), the one after our error flag + 8, then + 8 for every 8
                if (!listen_only()) {
                    state_.rec += state_.rec <= kRecCap ? 1 : 0;
                    while (state_.rec <= kRecCap) {
                        state_.rec += kErrorStep;
                    }
                }
                state_.latched_esr |= esr::kStuffError | esr::kErrorInterrupt;
                statistics_.rx_errors++;
                update_fault_state();
                update_irq();
            }
            break;
        case BusFault::Mode::Dominant:  // (begins in our next frame)
        case BusFault::Mode::Alone:     // (the other node's frames decide at their start)
            break;
    }
}

// The bus goes dominant at t under our frame and stays so: a bit 1 error, then + 8 until bus off.
void FlexCan::stuck_dominant(uint64_t t) {
    uint32_t tec = state_.tec + 2 * kErrorStep;
    uint64_t bits = kBitErrorToBusOffStartBits;
    while (tec <= kBusOffAbove) {
        tec += kErrorStep;
        bits += kDominantBitsPerStep;
    }
    state_.attempt_outcome = Outcome::DominantTx;
    state_.attempt_esr = esr::kBit1Error;
    state_.attempt_tec = tec;
    state_.attempt_rec = state_.rec;
    state_.attempt_end = t + bits * bit_ticks_;
}

// The gaps between a faulty node's error flags are exponential: periodic ones would alias with periodic traffic.
void FlexCan::plan_error_flag(uint64_t t, size_t fault) {
    const WireFault& f = wire_faults_[fault];
    state_.next_error_flag[fault] = kNever;
    if (f.error_period != kNever) {
        const double gap = -std::log1p(-next_uniform(state_.error_rng[fault])) * double(f.error_period);
        // (the fault's end stops it)
        state_.next_error_flag[fault] = common::later(t, std::max(bit_ticks_, to_ticks(std::floor(gap), 1)));
    }
}

// The flag destroys the frame on the bus; on an idle one it is a start of frame and a stuff error for every receiver.
void FlexCan::error_flag(uint64_t t, size_t fault) {
    plan_error_flag(t, fault);
    if (loop_back()) {
        return;
    }
    if (state_.attempt != Attempt::None) {
        destroy(t, wire_faults_[fault].error);
    } else if (dominant(t)) {
        return;
    } else if (state_.fault_state == FaultState::BusOff && state_.recessive_since != kNever &&
               t >= state_.recessive_since) {
        end_recessive_run(t);
        state_.recessive_since = t + kErrorFlagBits * bit_ticks_;
    } else if (running()) {
        if (state_.rec <= kRecCap && !listen_only()) {
            state_.rec++;
        }
        state_.latched_esr |= esr::kStuffError | esr::kErrorInterrupt;
        statistics_.rx_errors++;
        update_fault_state();
        update_irq();
    }
}

// ---- alone with one other node

const FlexCan::WireFault* FlexCan::alone(uint64_t t) const {
    const auto found = std::ranges::find_if(
        wire_faults_, [t](const WireFault& f) { return f.mode == BusFault::Mode::Alone && f.active(t); });
    return found != wire_faults_.end() && !loop_back() ? &*found : nullptr;
}

// Our bit rate against the other node's: 0 within the tolerance, -1 slower, 1 faster.
int FlexCan::rate_mismatch(uint64_t bus_bit_ticks) const {
    const double bus = double(bus_bit_ticks);
    const double own = double(bit_ticks_);
    if (std::abs(own - bus) <= kRateTolerance * bus) {
        return 0;
    }
    return own > bus ? -1 : 1;
}

bool FlexCan::acknowledges_peer(uint64_t bus_bit_ticks) const {
    return running() && !listen_only() && !not_driven() && rate_mismatch(bus_bit_ticks) == 0;
}

bool FlexCan::peer_frame_loses_its_ack(const State& state, uint64_t t) const {
    return state.attempt == Attempt::Peer && !state.attempt_completed && state.attempt_outcome == Outcome::Ok &&
           alone(t) != nullptr;
}

// Has the module, by t, seen the recessive bits it needs, in the last frame's tail and the idle bus after it?
bool FlexCan::integrated_alone(uint64_t t) {
    if (!state_.lone_integrated && !mcr().stopped()) {
        const uint64_t needed = kIntegrationBits * bit_ticks_;
        const uint64_t ran_from = state_.integrated_at > needed ? state_.integrated_at - needed : 0;
        const uint64_t quiet_from =
            state_.lone_tail_start == kNever ? ran_from : std::max(ran_from, state_.lone_tail_start);
        state_.lone_integrated = t >= quiet_from + needed;
    }
    return state_.lone_integrated;
}

// The other node's frame at t, which this module does not acknowledge. What the module counts for it is planned now and
// applied at its end.
void FlexCan::start_unacknowledged(uint64_t t, size_t queued) {
    peer_frame_ = rx_queue_[queued];
    rx_queue_.erase(rx_queue_.begin() + std::ptrdiff_t(queued));
    const uint64_t bit = alone(t)->bit_ticks;
    const bool sender_passive = peer(peer_frame_.transmitter).tec >= kPassiveAt;
    // (the error flag starts at the ACK delimiter)
    const uint64_t bits =
        frame_bits(peer_frame_.frame).to_ack_delimiter - 1 + kErrorFrameBits + (sender_passive ? kSuspendBits : 0);
    const bool stopped = mcr().stopped();

    state_.lone_bit_ticks = bit;
    state_.attempt = Attempt::Peer;
    state_.attempt_outcome = Outcome::Unacknowledged;
    state_.attempt_completed = false;
    state_.attempt_unseen = stopped;
    state_.attempt_start = t;
    state_.attempt_end = t + bits * bit;
    state_.attempt_match = state_.attempt_end;
    state_.attempt_esr = 0;
    state_.attempt_tec = state_.tec;
    state_.attempt_rec = state_.rec;

    if (stopped) {
        return;
    }
    if (state_.fault_state == FaultState::BusOff) {
        end_recessive_run(t);
        state_.recessive_since = state_.attempt_end - (sender_passive ? kPassiveTailBits : kActiveTailBits) * bit;
    } else if (integrated_alone(t)) {
        plan_alone_counts(bits * bit, sender_passive);
    }
}

void FlexCan::plan_alone_counts(uint64_t frame_ticks, bool sender_passive) {
    // Whole steps of the frame's time, from ticks: a quotient of seconds can fall just short of the whole number.
    const auto steps_of = [&](double seconds) {
        return frame_ticks / std::max<uint64_t>(1, to_ticks(seconds, clocks_.tick_hz));
    };
    const bool own_request = state_.tx_pending && pick_tx().has_value();
    const bool passive = is_passive(state_.tec, state_.rec);
    uint32_t tec = state_.tec;
    uint32_t rec = state_.rec;
    uint32_t errors = 0;

    if (not_driven()) {
        errors = esr::kBit0Error;
        if (sender_passive && !state_.lone_sender_passive) {
            errors |= esr::kBit1Error | esr::kFormError;  // (the first frame its sender ends passive)
        }
        if (own_request && (!state_.lone_suspended || sender_passive)) {
            tec += kErrorStep;  // its start reads recessive
            while (!passive && tec - kErrorStep < kPassiveAt && tec <= kBusOffAbove) {
                tec += kErrorStep;  // and so do its error flag's bits
            }
            state_.lone_suspended = !sender_passive;
        } else {
            state_.lone_suspended = false;
            if (sender_passive) {
                while (rec <= kRecCap) {
                    rec += kErrorStep;
                }
            } else if (rec <= kRecCap) {
                rec++;
            }
        }
    } else if (!own_request) {
        state_.lone_try_time = 0;
        errors = esr::kBit1Error | esr::kFormError | esr::kStuffError;
        if (rec <= kRecCap) {
            rec = std::min(rec + kMismatchRxErrors, kRecCap + 1);
        }
    } else if (rate_mismatch(state_.lone_bit_ticks) < 0) {
        errors = esr::kBit1Error | esr::kFormError;
        if (!passive) {
            state_.lone_try_time = 0;
            for (uint64_t steps = steps_of(kSlowActiveErrorS); steps > 0 && tec < kPassiveAt; --steps) {
                tec += kErrorStep;
            }
        } else {
            const uint64_t per_error = std::max<uint64_t>(1, to_ticks(kSlowPassiveErrorS, clocks_.tick_hz));
            state_.lone_try_time += frame_ticks;
            if (state_.lone_try_time < per_error) {
                errors = esr::kAckError;
            }
            tec += kErrorStep * uint32_t(state_.lone_try_time / per_error);
            state_.lone_try_time %= per_error;
        }
    } else if (rec <= kRecCap) {
        errors = esr::kBit1Error | esr::kFormError | esr::kStuffError;
        for (uint64_t steps = steps_of(kFastClimbS); steps > 0 && rec <= kRecCap; --steps) {
            rec += kFastClimbStep;
        }
    } else {
        errors = esr::kAckError;  // (its frame goes out unacknowledged, which a passive transmitter does not count)
    }

    state_.lone_sender_passive = sender_passive;
    state_.attempt_esr = errors;
    state_.attempt_tec = std::min(tec, kBusOffAbove + 1);
    state_.attempt_rec = rec;
}

// The sender counts its ACK error, unless it is passive, and sends the frame again.
void FlexCan::finish_unacknowledged(uint64_t t) {
    state_.attempt = Attempt::None;
    PeerTransmitter& sender = peer(peer_frame_.transmitter);
    const bool sender_passive = sender.tec >= kPassiveAt;
    state_.lone_tail_start = t - (sender_passive ? kPassiveTailBits : kActiveTailBits) * state_.lone_bit_ticks;
    sender.tec += sender_passive ? 0 : kErrorStep;

    if (state_.attempt_esr != 0 && listening_to_peer()) {
        state_.latched_esr |= state_.attempt_esr | esr::kErrorInterrupt;
        (state_.attempt_tec > state_.tec ? statistics_.tx_errors : statistics_.rx_errors)++;
        state_.tec = state_.attempt_tec;
        state_.rec = state_.attempt_rec;
    }
    requeue_peer_frame();
    if (state_.tec > kBusOffAbove) {
        enter_bus_off(t);
    } else {
        update_fault_state();
    }
    update_irq();
}

// The module leaves freeze under such a frame. Measured: a faster one counts in what is left of it, though the frame has
// nowhere the recessive bits it would have to see first.
void FlexCan::rejoin_alone(uint64_t t) {
    const WireFault* lone = alone(t);
    if (lone != nullptr && state_.attempt == Attempt::Peer && state_.attempt_outcome == Outcome::Unacknowledged &&
        state_.attempt_end > t && state_.fault_state != FaultState::BusOff && rate_mismatch(lone->bit_ticks) > 0) {
        state_.attempt_unseen = false;
        state_.lone_integrated = true;
        plan_alone_counts(state_.attempt_end - t, peer(peer_frame_.transmitter).tec >= kPassiveAt);
    }
}

}  // namespace sim::peripherals
