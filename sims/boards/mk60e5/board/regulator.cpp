#include "mk60e5/board/regulator.h"

#include <algorithm>

#include "common/snapshot_io.h"
#include "common/time.h"

namespace sim::mk60e5 {

using common::get_value;
using common::put_value;

Regulator::Regulator(const common::FaultSite& site)
    : common::Timed("regulator", common::Timing::Timed),
      hold_fault_(site, "hold",
                  "the self-hold ignores the firmware's power-down request (the supply stays after the after-run)",
                  "stuck", false, [this](int, const bool& stuck) { set_hold_stuck(stuck); }) {
}

uint64_t Regulator::now() const {
    return input_time_ != kNever ? input_time_ : clock_.now();
}

void Regulator::note(EventKind kind, uint8_t cause) {
    constexpr size_t kMaxLoggedEvents = 1000;
    events_++;
    if (log_.size() < kMaxLoggedEvents) {
        log_.push_back({clock_.connected() ? common::to_seconds(now(), clock_.hz()) : 0.0, kind, cause});
    }
}

void Regulator::note(sc560002::ResetEvent event, uint8_t cause) {
    switch (event) {
        case sc560002::ResetEvent::Reset: note(EventKind::Reset, cause); return;
        case sc560002::ResetEvent::BootLoaderEntered: note(EventKind::BootLoaderEntered, cause); return;
    }
}

// ------------------------------------------------------------------------------------------------------ the supply

void Regulator::set_inputs(double kl30, bool kl15, uint64_t at) {
    if (kl30 == kl30_ && kl15 == kl15_) {
        return;
    }
    kl30_ = kl30;
    kl15_ = kl15;
    change_inputs_at(at);
}

// The nets and the log take the time of the change, not the processor's present. (The reset that power-good starts
// comes at the next instruction boundary all the same.)
void Regulator::change_inputs_at(uint64_t at) {
    input_time_ = at;
    ignition_.set(kl15_, at);
    rail_.set(volts(), at);
    update();
    input_time_ = kNever;
}

void Regulator::init() {
    ignition_.publish(now());
    rail_.publish(now());
}

void Regulator::update() {
    const bool enough = volts() >= (on_ ? v_off : v_on);
    const bool want_on = enough && (kl15_ || hold_);
    if (want_on == on_) {
        return;
    }
    on_ = want_on;
    hold_ = want_on;
    note(on_ ? EventKind::PowerOn : EventKind::PowerOff, 0);
    good_.set(on_, now());
}

void Regulator::asic_write(uint32_t index, uint16_t value) {
    if (index != kAsicRegHoldIndex || (value & kAsicHoldRelease) == 0) {
        return;
    }
    if (kl15_ || (hold_ && hold_stuck_)) {
        refuse_release();
        return;
    }
    if (!hold_) {
        return;
    }
    hold_ = false;
    releases_++;
    note(EventKind::HoldReleased, 0);
    update();
}

void Regulator::refuse_release() {
    refused_++;
    if (refused_ == 1) {
        note(EventKind::ReleaseRefused, 0);
    }
}

// --------------------------------------------------------------------------------------- the cut in an EEPROM write

void Regulator::cut_on_write(double after, double fraction, double off_for, std::optional<EepromRange> block) {
    cut_ = {.armed = true, .after = after, .fraction = fraction, .off_for = off_for, .block = block};
}

void Regulator::write_cycle_started(uint64_t start, uint64_t end, std::optional<uint32_t> address) {
    if (!cut_.armed || !clock_.connected() || common::to_seconds(start, clock_.hz()) < cut_.after) {
        return;
    }
    if (cut_.block &&
        (!address || *address < cut_.block->address || *address >= cut_.block->address + cut_.block->size)) {
        return;
    }
    cut_.armed = false;
    cut_.at = start + uint64_t(double(end - start) * cut_.fraction);
}

uint64_t Regulator::next_event() const {
    return std::min(cut_.at, cut_.back);
}

// However late it comes, the supply is off from the cut's own time on and for off_for.
void Regulator::sync(uint64_t now) {
    if (now >= cut_.at) {
        const uint64_t at = cut_.at;
        cut_.at = kNever;
        cut_.back = at + uint64_t(cut_.off_for * double(clock_.hz()));
        cut_low_ = true;
        change_inputs_at(at);
    }
    if (now >= cut_.back) {
        const uint64_t at = cut_.back;
        cut_.back = kNever;
        cut_low_ = false;
        change_inputs_at(at);
    }
}

// ------------------------------------------------------------------------------------------------------- snapshots

void Regulator::save(std::vector<uint8_t>& out) const {
    put_value(out, kl30_);
    put_value(out, kl15_);
    put_value(out, hold_);
    put_value(out, on_);
    put_value(out, hold_stuck_);
    put_value(out, releases_);
    put_value(out, refused_);
    put_value(out, cut_.armed);
    put_value(out, cut_.after);
    put_value(out, cut_.fraction);
    put_value(out, cut_.off_for);
    put_value(out, cut_.block.has_value());
    put_value(out, cut_.block.value_or(EepromRange{}));
    put_value(out, cut_.at);
    put_value(out, cut_.back);
    put_value(out, cut_low_);
    put_value(out, events_);
    put_value(out, uint32_t(log_.size()));
    for (const Event& event : log_) {
        put_value(out, event.t);
        put_value(out, event.kind);
        put_value(out, event.cause);
    }
}

void Regulator::load(const uint8_t*& in) {
    get_value(in, kl30_);
    get_value(in, kl15_);
    get_value(in, hold_);
    get_value(in, on_);
    get_value(in, hold_stuck_);
    get_value(in, releases_);
    get_value(in, refused_);
    get_value(in, cut_.armed);
    get_value(in, cut_.after);
    get_value(in, cut_.fraction);
    get_value(in, cut_.off_for);
    bool has_block = false;
    EepromRange block;
    get_value(in, has_block);
    get_value(in, block);
    cut_.block = has_block ? std::optional(block) : std::nullopt;
    get_value(in, cut_.at);
    get_value(in, cut_.back);
    get_value(in, cut_low_);
    get_value(in, events_);
    uint32_t events = 0;
    get_value(in, events);
    log_.assign(events, Event{});
    for (Event& event : log_) {
        get_value(in, event.t);
        get_value(in, event.kind);
        get_value(in, event.cause);
    }

    // The chips on the nets restore their own state.
    good_.restore(on_);
    ignition_.restore(kl15_);
    rail_.restore(volts());
}

}  // namespace sim::mk60e5
