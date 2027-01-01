// The registers, the module's modes, its interrupts and snapshots.
#include "flexcan/flexcan.h"

#include <algorithm>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <spdlog/spdlog.h>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "common/time.h"
#include "confinement.h"
#include "message_buffer.h"

namespace sim::peripherals {

using namespace flexcan;

namespace {

// Measured: a running module grants a freeze at the next boundary of its bit clock and this much later, the request
// crossing into the protocol engine's clock domain and the acknowledge back. Leaving freeze, enabling the module and a
// soft reset (about half a microsecond on the bench) complete at once here.
constexpr double kFreezeAckLatencyS = 0.2e-6;
// Measured: within a bit time of leaving freeze a new one is granted this long after its request, whatever the bit
// clock's phase. Whether the time follows the bit time is not known.
constexpr double kRefreezeAckLatencyS = 0.875e-6;

// ESR, for a frame of ours that starts on an idle bus: TXRX sets at its start, IDLE clears a bit later (measured).
constexpr uint64_t kIdleClearBits = 1;
constexpr uint32_t kWarningAt = 96;

constexpr uint32_t kCodeBusyBit = uint32_t{1} << 24;  // in the CS word: CODE's bit 0

size_t register_bytes(const Variant& v) {
    return v.has_individual_masks() ? kIndividualMasks + 4 * v.buffers : kBuffers + kBufferBytes * v.buffers;
}

// A seed of its own for each name (FNV-1a).
uint64_t seed_of(std::string_view name) {
    uint64_t hash = 0xCBF29CE484222325;
    for (const char c : name) {
        hash = (hash ^ uint8_t(c)) * 0x100000001B3;
    }
    return hash;
}

// Whether an access of `size` at `offset` touches the byte `at`.
constexpr bool touches(uint32_t offset, unsigned size, uint32_t at) {
    return offset <= at && at < offset + size;
}

}  // namespace

FlexCan::FlexCan(std::string name, const Variant& variant, Clocks clocks)
    : MmioDevice(std::move(name), common::Timing::Timed),
      buffer_irq(variant.groups.size()),
      variant_(variant),
      clocks_(clocks),
      mcr_out_of_reset_(variant.mcr_out_of_reset),
      error_seed_(seed_of(this->name())),
      regs_(register_bytes(variant)),
      bit_ticks_(1) {
    if (clocks.tick_hz == 0 || clocks.system_hz == 0 || clocks.oscillator_hz == 0) {
        throw std::invalid_argument("flexcan: a clock of 0 Hz");
    }
    reset();
}

void FlexCan::reset() {
    regs_.clear();
    for (const Register& r : kRegisters) {
        regs_.set32(r.offset, r.reset);
    }
    set_mcr(Mcr(mcr_out_of_reset_));
    const State before = std::exchange(state_, State{});
    state_.present = before.present;  // (time goes on)
    keep_the_wire(before);
    bit_ticks_ = clocks_.bit_ticks(Control(state_.taken_cr));
    update_irq();
    try_start(state_.present);  // (the frame behind ours)
    replan();
}

void FlexCan::set_mcr_out_of_reset(uint32_t mcr) {
    Variant variant = variant_;
    variant.mcr_out_of_reset = mcr;
    if (!is_sound(variant)) {
        throw std::invalid_argument("flexcan: an MCR the module cannot have out of reset");
    }
    mcr_out_of_reset_ = mcr;
    set_mcr(Mcr(mcr));
}

// What the bus does is not the module's: through a reset another node's frame runs on to its end, unseen, as one that
// began while the module was stopped, and the queue, the transmitters' counts and the wire's faults go on. A frame of
// ours ends.
void FlexCan::keep_the_wire(const State& before) {
    if (before.attempt == Attempt::Peer) {
        if (peer_frame_loses_its_ack(before, before.present)) {
            rx_queue_.push_front(peer_frame_);
        } else {
            state_.attempt = Attempt::Peer;
            state_.attempt_outcome = before.attempt_outcome;
            state_.attempt_start = before.attempt_start;
            state_.attempt_end = before.attempt_end;
            state_.attempt_valid = before.attempt_valid;
            state_.attempt_match = before.attempt_match;
            state_.attempt_stamp = before.attempt_stamp;
            state_.attempt_completed = before.attempt_completed;
            state_.attempt_unseen = true;
        }
    }
    state_.next_boundary = before.next_boundary;
    state_.dominant_since = before.dominant_since;
    state_.next_error_flag = before.next_error_flag;
    state_.error_rng = before.error_rng;
    state_.lone_tail_start = before.lone_tail_start;
    state_.lone_bit_ticks = before.lone_bit_ticks;
    state_.lone_sender_passive = before.lone_sender_passive;
}

// The next event may have moved: earlier, the machine's quantum has to end there.
void FlexCan::replan() {
    state_.next_event = next().time;
    if (host) {
        host->reschedule(state_.next_event);
    }
}

void FlexCan::sync(uint64_t now) {
    now = std::max(now, state_.present);
    run_to(now);
    state_.present = now;
}

// ---- modes

bool FlexCan::running() const {
    return !mcr().stopped() && state_.fault_state != FaultState::BusOff;
}

bool FlexCan::loop_back() const {
    return control().has(Control::kLoopBack);
}

bool FlexCan::listen_only() const {
    return control().has(Control::kListenOnly);
}

uint32_t FlexCan::bit_rate() const {
    if (mcr().stopped()) {
        return 0;
    }
    const Control taken(state_.taken_cr);
    return uint32_t(clocks_.source_hz(taken) / (uint64_t{taken.prescaler()} * taken.quanta()));
}

// From when the module may leave the bus: at once if it takes part in no frame, else at that frame's intermission (a
// failed one: the end of its error frame). Measured: the frame is completed and stored first.
uint64_t FlexCan::freeze_allowed_from() const {
    const bool takes_part =
        state_.attempt == Attempt::Own || (state_.attempt == Attempt::Peer && !state_.attempt_unseen);
    if (!takes_part || state_.fault_state == FaultState::BusOff) {
        return 0;
    }
    return state_.attempt_outcome == Outcome::Ok ? state_.attempt_end - kIntermissionBits * bit_ticks_
                                                 : state_.attempt_end;
}

uint64_t FlexCan::freeze_due_time() const {
    if (state_.freeze_request_at == kNever) {
        return kNever;
    }
    const ControllerFault* late = controller_fault(ControllerFaultKind::FreezeAckDelay, state_.freeze_request_at);
    const uint64_t due =
        delayed_due(ControllerFaultKind::FreezeAckDelay, state_.freeze_request_at, state_.freeze_request_reads);
    // a delay counted in reads replaces the module's own latency
    const bool by_reads = late != nullptr && late->polls;
    return std::max({freeze_allowed_from(), due, by_reads ? 0 : state_.freeze_earliest});
}

// The bit clock runs from tick 0 at the bit time last taken.
uint64_t FlexCan::next_bit_boundary(uint64_t t) const {
    return (t + bit_ticks_ - 1) / bit_ticks_ * bit_ticks_;
}

void FlexCan::enter_freeze(uint64_t t) {
    const Mcr before = mcr();
    state_.freeze_request_at = kNever;
    set_mcr(before.with_status(true, before.disabled()));
    module_stop_changed(before.stopped(), t, true);
}

// Measured: at once from freeze and on an idle bus, else at the end of the frame's intermission, which is later than a
// freeze.
uint64_t FlexCan::disable_due_time() const {
    if (state_.disable_request_at == kNever) {
        return kNever;
    }
    uint64_t frame_end = mcr().frozen() ? 0 : freeze_allowed_from();
    if (frame_end != 0 && state_.attempt_outcome == Outcome::Ok) {
        frame_end = state_.attempt_end;
    }
    return std::max(frame_end, delayed_due(ControllerFaultKind::DisableAckDelay, state_.disable_request_at,
                                           state_.disable_request_reads));
}

void FlexCan::enter_disable(uint64_t t) {
    const Mcr before = mcr();
    state_.disable_request_at = kNever;
    set_mcr(before.with_status(before.frozen(), true));
    module_stop_changed(before.stopped(), t, true);
    update_irq();  // (a wake-up request ends with disable mode's start)
}

// Only a fault keeps a soft reset pending.
uint64_t FlexCan::soft_reset_due_time() const {
    return state_.soft_reset_request_at == kNever
               ? kNever
               : delayed_due(ControllerFaultKind::SoftResetDelay, state_.soft_reset_request_at,
                             state_.soft_reset_request_reads);
}

bool FlexCan::soft_reset_completes_now(uint64_t t) {
    if (controller_fault(ControllerFaultKind::SoftResetHang, t) != nullptr) {
        return false;
    }
    if (state_.soft_reset_request_at == kNever) {
        if (controller_fault(ControllerFaultKind::SoftResetDelay, t) == nullptr) {
            return true;
        }
        state_.soft_reset_request_at = t;
        state_.soft_reset_request_reads = 0;
    }
    return soft_reset_due_time() <= t;
}

// MCR but for MDIS, TIMER, ECR, ESR, IMR and IFR go back to their reset values; CR, the masks and the buffers stay.
void FlexCan::soft_reset(uint64_t t) {
    const bool counted = state_.fault_state != FaultState::ErrorActive || state_.tec != 0 || state_.rec != 0;
    const uint32_t kept = mcr().bits() & Mcr::kDisable;
    state_.soft_reset_request_at = kNever;
    state_.freeze_request_at = kNever;
    state_.disable_request_at = kNever;
    regs_.set32(kMcr, find_register(kMcr)->reset);
    set_mcr(Mcr(kept | (variant_.mcr_out_of_reset & ~Mcr::kDisable)).with_status(true, true));
    regs_.set32(kImrh, 0);
    regs_.set32(kImrl, 0);
    state_.flags = 0;
    clear_lock();
    state_.read_since_frame = 0;
    state_.tec = 0;
    state_.rec = 0;
    state_.fault_state = FaultState::ErrorActive;
    state_.latched_esr = 0;
    state_.own_suspend_until = 0;
    drop_next_frame();
    set_timer(t, 0);

    // Another node's frame goes on without the module, unless our acknowledge was the only one; ours ends, and is
    // sent again.
    switch (state_.attempt) {
        case Attempt::None:
            break;
        case Attempt::Own:
            state_.tx_pending = true;
            state_.attempt = Attempt::None;
            break;
        case Attempt::Peer:
            if (peer_frame_loses_its_ack(state_, t)) {
                rx_queue_.push_front(peer_frame_);
                state_.attempt = Attempt::None;
            } else {
                state_.attempt_unseen = true;
            }
            break;
    }
    if (counted && on_fault_state) {
        on_fault_state(state_.fault_state);
    }
    update_irq();
    try_start(t);  // (the frame behind ours)
}

// Requests whose delay is counted in reads of MCR; the others are granted when their time comes.
void FlexCan::grant_on_mcr_read(uint64_t t) {
    if (state_.soft_reset_request_at != kNever) {
        state_.soft_reset_request_reads++;
        if (soft_reset_due_time() <= t) {
            soft_reset(t);
        }
    }
    if (state_.freeze_request_at != kNever) {
        state_.freeze_request_reads++;
        if (freeze_due_time() <= t) {
            enter_freeze(t);
        }
    }
    if (state_.disable_request_at != kNever) {
        state_.disable_request_reads++;
        if (disable_due_time() <= t) {
            enter_disable(t);
        }
    }
    replan();
}

void FlexCan::mcr_written(Mcr before, uint64_t t) {
    if (state_.soft_reset_request_at != kNever) {  // (SOFTRST stays set while a reset is pending)
        set_mcr(Mcr(mcr().bits() | Mcr::kSoftReset));
    }
    const Mcr written = mcr();
    if (written.soft_reset_requested() && soft_reset_completes_now(t)) {
        soft_reset(t);
        return;
    }

    // (a hung soft reset leaves the bits as written)
    if (!written.soft_reset_requested() || state_.soft_reset_request_at != kNever) {
        // The freeze is decided before the module may run, so that no frame starts between disable and freeze mode.
        if (!written.freeze_requested() || written.disable_requested()) {
            state_.freeze_request_at = kNever;
        } else if (!before.frozen() && state_.freeze_request_at == kNever) {
            state_.freeze_request_at = t;
            state_.freeze_request_reads = 0;
            const bool just_left = state_.left_freeze_at != kNever && t < state_.left_freeze_at + bit_ticks_;
            if (before.disabled()) {
                state_.freeze_earliest = t;
            } else if (just_left) {
                state_.freeze_earliest = t + common::to_ticks(kRefreezeAckLatencyS, clocks_.tick_hz);
            } else {
                state_.freeze_earliest = next_bit_boundary(t) + common::to_ticks(kFreezeAckLatencyS, clocks_.tick_hz);
            }
        }
        if (before.frozen() && !written.freeze_requested()) {
            state_.left_freeze_at = t;
        }
        const bool in_freeze = written.freeze_requested() && (before.frozen() || freeze_due_time() <= t);
        if (in_freeze) {
            state_.freeze_request_at = kNever;
        }

        if (!written.disable_requested()) {
            state_.disable_request_at = kNever;
        } else if (!before.disabled() && state_.disable_request_at == kNever) {
            state_.disable_request_at = t;
            state_.disable_request_reads = 0;
        }
        set_mcr(written.with_status(in_freeze, before.disabled()));  // (what the disable request is decided with)
        const bool in_disable = written.disable_requested() && (before.disabled() || disable_due_time() <= t);
        if (in_disable) {
            state_.disable_request_at = kNever;
        }
        set_mcr(written.with_status(in_freeze, in_disable));
    }
    module_stop_changed(before.stopped(), t, !written.soft_reset_requested());
    update_irq();
}

// The module stopped (frozen or disabled) or started at t. `timer_follows`: not for a hung soft reset.
void FlexCan::module_stop_changed(bool was_stopped, uint64_t t, bool timer_follows) {
    const bool is_stopped = mcr().stopped();
    if (was_stopped == is_stopped) {
        return;
    }
    if (timer_follows) {
        set_timer(t, timer_value(t, was_stopped));
    }

    // Bus off, the recovery count stops with the module, and starts from a new run: after the frame on the bus, whose
    // last bits, from its ACK delimiter on, are recessive.
    if (state_.fault_state == FaultState::BusOff) {
        if (is_stopped) {
            end_recessive_run(t);
        } else {
            const uint64_t tail = kIntegrationBits * bit_ticks_;
            state_.recessive_since =
                state_.bus_off_traffic_until > t + tail ? state_.bus_off_traffic_until - tail : t;
        }
    }

    if (is_stopped) {
        drop_next_frame();  // (a frame moved out but not started stays requested in its buffer)
        state_.lone_integrated = false;
        state_.lone_suspended = false;
    } else {
        take_bit_timing(t);
        state_.integrated_at = next_bit_boundary(t) + kIntegrationBits * bit_ticks_;
        rejoin_alone(t);
        try_start(t);
    }
}

// ---- time

uint32_t FlexCan::timer_value(uint64_t t, bool stopped) const {
    const uint64_t counted = stopped || t < state_.timer_base_time ? 0 : (t - state_.timer_base_time) / bit_ticks_;
    return uint32_t((state_.timer_base_value + counted) & 0xFFFF);
}

uint32_t FlexCan::timer_value(uint64_t t) const {
    return timer_value(t, mcr().stopped());
}

void FlexCan::set_timer(uint64_t t, uint32_t value) {
    state_.timer_base_time = t;
    state_.timer_base_value = value;
}

// The module leaves freeze: the bus takes CR's bit timing from now on, and TIMER keeps its count.
void FlexCan::take_bit_timing(uint64_t t) {
    set_timer(t, timer_value(t));
    state_.taken_cr = control().bits();
    const Control taken(state_.taken_cr);
    bit_ticks_ = clocks_.bit_ticks(taken);
    if ((taken.bits() & Control::kTiming) != logged_timing_) {
        logged_timing_ = taken.bits() & Control::kTiming;
        SPDLOG_INFO("{}: CR 0x{:08x}: {} bit/s", name(), taken.bits(), bit_rate());
    }
}

void FlexCan::set_system_clock(uint64_t hz, uint64_t now) {
    if (hz == 0) {
        throw std::invalid_argument("flexcan: a clock of 0 Hz");
    }
    sync(now);
    clocks_.system_hz = hz;
    if (Control(state_.taken_cr).has(Control::kSystemClock)) {  // (from the oscillator, TIMER keeps its phase too)
        set_timer(state_.present, timer_value(state_.present));
        bit_ticks_ = clocks_.bit_ticks(Control(state_.taken_cr));
        replan();
    }
}

// ---- what the registers read

// ESR shows an error state's change as the counter passes 128, not at the attempt's end.
uint32_t FlexCan::esr_value(uint64_t t) const {
    uint32_t v = state_.latched_esr;
    const uint32_t tec = tec_shown(t);
    if (climb_steps(t) > 0) {
        v |= state_.attempt_esr | esr::kErrorInterrupt;
    }

    // Measured: entering bus off it reads error active, with TEC 0 and TXWRN, for about a bit time; and while bus off
    // TXWRN follows the count of sequences TXECTR shows.
    const bool bus_off = state_.fault_state == FaultState::BusOff;
    const bool entering_bus_off = bus_off && t < state_.bus_off_shown_from;
    if (entering_bus_off) {
        v |= esr::kTxWarning | esr::kTransmitting;
    }
    if ((bus_off ? bus_off_sequences(t) : tec) >= kWarningAt) {
        v |= esr::kTxWarning;
    }
    if (state_.rec >= kWarningAt) {
        v |= esr::kRxWarning;
    }

    if (state_.attempt == Attempt::Own) {
        v |= esr::kTransmitting;
        if (state_.attempt_from_idle && t < state_.attempt_start + kIdleClearBits * bit_ticks_ && !dominant(t)) {
            v |= esr::kIdle;
        }
    } else if (state_.attempt == Attempt::None && running() && !dominant(t)) {
        v |= esr::kIdle;
    }

    switch (state_.fault_state) {
        case FaultState::ErrorActive:
            // (listen-only mode is error passive: RM table 22-11)
            v |= tec >= kPassiveAt || listen_only() ? esr::kErrorPassive : 0;
            break;
        case FaultState::ErrorPassive:
            v |= esr::kErrorPassive;
            break;
        case FaultState::BusOff:
            v |= entering_bus_off ? 0 : esr::kBusOff;
            break;
    }
    return v;
}

// The error steps of a bit 0 climb (plan_bit0_climb) shown by t, one per bit: the attempt applies them at its end.
uint32_t FlexCan::climb_steps(uint64_t t) const {
    const bool climbing = state_.attempt == Attempt::Own && state_.attempt_outcome == Outcome::Bit0Error &&
                          t >= state_.attempt_start && t < state_.attempt_end && state_.attempt_tec > state_.tec;
    if (!climbing) {
        return 0;
    }
    const uint64_t steps = (state_.attempt_tec - state_.tec) / kErrorStep;
    return uint32_t(std::min(steps, (t - state_.attempt_start) / bit_ticks_));
}

uint32_t FlexCan::tec_shown(uint64_t t) const {
    return std::min(state_.tec + kErrorStep * climb_steps(t), kBusOffAbove);
}

bool FlexCan::in_buffers(uint32_t offset) const {
    return offset >= kBuffers && offset < kBuffers + kBufferBytes * variant_.buffers;
}

bool FlexCan::in_individual_masks(uint32_t offset) const {
    return variant_.has_individual_masks() && offset >= kIndividualMasks &&
           offset < kIndividualMasks + 4 * variant_.buffers;
}

uint32_t FlexCan::word_value(uint32_t word, uint64_t t) const {
    switch (word) {
        case kTimer:
            return timer_value(t);
        case kEcr: {  // TXECTR counts the recovery's sequences while bus off
            const bool bus_off = state_.fault_state == FaultState::BusOff;
            return (std::min(state_.rec, 0xFFu) << 8) | (bus_off ? bus_off_sequences(t) : tec_shown(t));
        }
        case kEsr:
            return esr_value(t);
        case kIfrh:
            return uint32_t(state_.flags >> 32);
        case kIfrl:
            return uint32_t(state_.flags);
    }
    if (in_individual_masks(word) && !mcr().frozen()) {
        return 0;  // (measured: they answer in freeze mode only, and take writes there only)
    }
    const uint32_t value = regs_.get32(word);
    const bool cs_in_use =
        in_buffers(word) && word % kBufferBytes == 0 && MessageBuffer::index_of(word) <= last_buffer_in_use();
    return cs_in_use ? value & ~kCodeBusyBit : value;
}

uint32_t FlexCan::peek(uint32_t offset, unsigned size) {
    uint32_t value = 0;
    for (unsigned i = 0; i < size; ++i) {
        const uint32_t at = offset + i;
        value = (value << 8) | Registers::slice(word_value(at & ~3u, now()), at, 1);
    }
    return value;
}

// ---- accesses. One that crosses a word is two on the bus.

uint32_t FlexCan::read(uint32_t offset, unsigned size) {
    const unsigned first = std::min(size, 4 - (offset & 3));
    const uint32_t value = read_word(offset, first);
    return first == size ? value : (value << (8 * (size - first))) | read_word(offset + first, size - first);
}

void FlexCan::write(uint32_t offset, unsigned size, uint32_t value) {
    const unsigned first = std::min(size, 4 - (offset & 3));
    write_word(offset, first, value >> (8 * (size - first)));
    if (first != size) {
        write_word(offset + first, size - first, value);
    }
}

void FlexCan::check_modelled(uint32_t offset, bool is_write) const {
    if (offset < kBuffers ? find_register(offset & ~3u) != nullptr
                          : in_buffers(offset) || in_individual_masks(offset)) {
        return;
    }
    static model_gap::Once<1024> read_once;
    static model_gap::Once<1024> write_once;
    model_gap::warn(is_write ? write_once : read_once, offset / 4,
                    "{}: {} of +0x{:03x}, where the FlexCAN has no register", name(), is_write ? "write" : "read",
                    offset);
}

void FlexCan::check_mcr_bits() const {
    static model_gap::Once<2> once;
    if ((mcr().bits() & Mcr::kWakeSource) != 0) {
        model_gap::warn(once, 0, "{}: MCR WAKSRC (the wake-up filter) set, not modelled", name());
    }
    if ((mcr().bits() & Mcr::kDoze) != 0) {
        model_gap::warn(once, 1, "{}: MCR DOZE set, not modelled", name());
    }
}

uint32_t FlexCan::read_word(uint32_t offset, unsigned size) {
    check_modelled(offset, false);
    const uint64_t t = now();
    const uint32_t word = offset & ~3u;
    if (offset < kMaxmb) {
        grant_on_mcr_read(t);
    }
    if (!controller_faults_.empty() && offset >= kBuffers) {
        apply_stuck_buffer_bits(t);
    }

    // (the value is the one before what the read does)
    const uint32_t value = Registers::slice(word_value(word, t), offset, size);
    if (word == kEsr && touches(offset, size, kEsr + 2)) {
        state_.latched_esr &= ~esr::kErrors;
    } else if (word == kTimer) {
        release_lock();
    } else if (in_buffers(word) && word % kBufferBytes == 0) {
        lock_on_cs_read(MessageBuffer::index_of(word));
    }
    return value;
}

// ECR takes a write in freeze mode only.
void FlexCan::write_ecr(uint32_t offset, unsigned size, uint32_t value) {
    if (!mcr().frozen()) {
        return;
    }
    const uint32_t written = Registers::merge((std::min(state_.rec, 0xFFu) << 8) | std::min(state_.tec, 0xFFu), offset,
                                              size, value);
    state_.rec = (written >> 8) & 0xFF;
    state_.tec = written & 0xFF;
    update_fault_state();
}

void FlexCan::write_buffer(uint32_t offset, unsigned size, uint32_t value) {
    const uint64_t t = now();
    const size_t mb = MessageBuffer::index_of(offset);
    const MessageBuffer buffer(regs_, mb);
    const bool was_receiving = buffer.receiving();
    const bool was_requested = buffer.transmit_requested();
    regs_.set(offset, size, value);
    apply_stuck_buffer_bits(t);
    if ((offset & ~3u) != buffer.offset()) {
        return;
    }

    deactivate_locked(mb);
    if (!was_receiving && buffer.receiving()) {
        state_.rx_armed_at[mb] = t;
    }
    // (its frame has moved out: it goes as it is, without the CODE's update and the flag)
    if (state_.attempt == Attempt::Own && mb == state_.attempt_mb) {
        state_.attempt_mb_deactivated = true;
    }
    if (state_.next_copied && mb == state_.next_mb) {
        state_.next_deactivated = true;
    }
    if (offset != buffer.offset()) {
        return;  // (not the CODE)
    }

    if ((buffer.raw_code() & 1) != 0) {
        if (size == 4 && (value == 0x5555'5555 || value == 0xAAAA'AAAA)) {
            return;  // (a RAM test's)
        }
        static model_gap::Once<16> once;
        model_gap::warn(once, buffer.raw_code(),
                        "{}: buffer {} written with CODE 0x{:x}, a BUSY code only the module sets: taken as inactive",
                        name(), mb, buffer.raw_code());
        return;
    }
    if (buffer.transmit_requested()) {
        if (!was_requested) {
            state_.tx_armed_at[mb] = t;  // (written again, a pending request keeps its place)
        }
        state_.tx_pending = true;
        try_start(t);
    }
}

void FlexCan::write_word(uint32_t offset, unsigned size, uint32_t value) {
    check_modelled(offset, true);
    const uint64_t t = now();
    const uint32_t word = offset & ~3u;
    const uint32_t ones = Registers::merge(0, offset, size, value);

    if (in_buffers(offset)) {
        write_buffer(offset, size, value);
    } else if (in_individual_masks(offset)) {
        if (mcr().frozen()) {
            regs_.set(offset, size, value);
            apply_stuck_buffer_bits(t);
        }
    } else if (word == kIfrh || word == kIfrl) {  // write 1 to clear
        state_.flags &= ~(uint64_t{ones} << (word == kIfrh ? 32 : 0));
        update_irq();
    } else if (word == kEsr) {
        state_.latched_esr &= ~(ones & esr::kInterrupts);
        update_irq();
    } else if (word == kEcr) {
        write_ecr(offset, size, value);
    } else if (const Register* r = find_register(word)) {
        const Mcr mcr_before = mcr();
        // (a narrow store merges with TIMER's count, not with the word last written)
        const uint32_t merged = Registers::merge(word_value(word, t), offset, size, value);
        const uint32_t of_mcr = word == kMcr ? variant_.mcr_bits << 16 : 0;
        const uint32_t fixed = word == kMcr ? variant_.mcr_fixed << 16 : 0;
        regs_.set32(word, (merged & (r->writable | of_mcr)) | fixed);
        if (offset < kMaxmb) {
            check_mcr_bits();
            mcr_written(mcr_before, t);
        } else if (word == kTimer) {
            set_timer(t, regs_.get32(kTimer));
        } else if (word == kCr) {
            // its modes take effect at once, and what listen-only mode held back may go now
            state_.tx_pending = true;
            try_start(t);
            update_irq();
        } else {
            update_irq();
        }
    }
    replan();
}

// ---- interrupts

void FlexCan::update_irq() {
    const uint64_t t = now();
    const uint64_t raised = state_.flags & ((uint64_t{regs_.get32(kImrh)} << 32) | regs_.get32(kImrl));
    for (size_t i = 0; i < buffer_irq.size(); ++i) {
        const BufferGroup& g = variant_.groups[i];
        const uint64_t mask = (~uint64_t{0} >> (64 - g.count)) << g.first;
        buffer_irq[i].set((raised & mask) != 0, t);
    }
    const auto latched = [this](uint32_t bit) { return (state_.latched_esr & bit) != 0; };
    error_irq.set(latched(esr::kErrorInterrupt) && control().has(Control::kErrorInterrupt), t);
    bus_off_irq.set(latched(esr::kBusOffInterrupt) && control().has(Control::kBusOffInterrupt), t);
    // (measured: it reaches the interrupt controller only once the module is out of disable mode)
    wake_irq.set(latched(esr::kWakeInterrupt) && mcr().wake_interrupt_enabled() && !mcr().disabled(), t);
}

// ---- snapshots

void FlexCan::save(std::vector<uint8_t>& out) const {
    regs_.save(out);
    common::put_value(out, state_);
    common::put_value(out, uint8_t(transceiver_off_));
    common::put_value(out, clocks_.system_hz);
    common::put_value(out, peer_frame_);
    common::put_value(out, uint64_t{rx_queue_.size()});
    for (const QueuedFrame& frame : rx_queue_) {
        common::put_value(out, frame);
    }
    common::put_value(out, uint64_t{peers_.size()});
    for (const PeerTransmitter& transmitter : peers_) {
        common::put_value(out, transmitter);
    }
}

void FlexCan::load(const uint8_t*& in) {
    regs_.load(in);
    common::get_value(in, state_);
    uint8_t off = 0;
    common::get_value(in, off);
    transceiver_off_ = off != 0;
    common::get_value(in, clocks_.system_hz);
    common::get_value(in, peer_frame_);
    uint64_t count = 0;
    common::get_value(in, count);
    rx_queue_.resize(count);
    for (QueuedFrame& frame : rx_queue_) {
        common::get_value(in, frame);
    }
    common::get_value(in, count);
    peers_.resize(count);
    for (PeerTransmitter& transmitter : peers_) {
        common::get_value(in, transmitter);
    }
    bit_ticks_ = clocks_.bit_ticks(Control(state_.taken_cr));
}

}  // namespace sim::peripherals
