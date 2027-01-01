#include "mk60e5/board/stage_status.h"

#include "common/snapshot_io.h"

namespace sim::mk60e5 {

namespace {

constexpr double kUnansweredSeconds = 0.0195;  // seen after 19 to 20 ms
constexpr double kUnansweredFastSeconds = 0.0005;
constexpr double kOpenLoadSlowSeconds = 0.0195;  // seen after 19 to 20 ms
constexpr double kOpenLoadFastSeconds = 0.0005;  // within 1 ms
constexpr double kOpenLoadHoldSeconds = 0.0005;  // within 1 ms of the drive's end; when in it is not measured
constexpr double kLoadedSeconds = 0.020;         // a load of 10 ms never shows
constexpr double kLoadedHoldSeconds = 0.002;
// The bit clears 79 to 94 us after the write that starts a drive, and sets 8 to 16 us after the one that ends it, both
// to the start of the read that shows it. The read is answered at its end, 7.7 us later: these are the middles, plus
// that. Whether the bit follows the motor's current or the stage is not known.
constexpr double kPumpConductingOnSeconds = 94e-6;
constexpr double kPumpConductingOffSeconds = 20e-6;

}  // namespace

void TimedLevel::set(bool level, uint64_t t) {
    if (level == high) {
        return;
    }

    if (high) {
        last_high_ticks = t - since;
    }
    high = level;
    since = t;
}

void StageStatus::track(const Conditions& conditions, uint64_t t) {
    if (conditions.open_load && !state_.open_load.high) {
        state_.open_load_slow_at_onset = state_.open_load_slow;
    }
    state_.unanswered.set(conditions.unanswered, t);
    state_.loaded.set(conditions.loaded, t);
    state_.open_load.set(conditions.open_load, t);
    state_.pump_current.set(conditions.pump_current, t);
}

void StageStatus::settle(uint64_t t) {
    if (state_.unanswered.high && t - state_.unanswered.since >= ticks(kUnansweredSeconds)) {
        state_.unanswered_latched = true;
    }
}

void StageStatus::rearm(uint64_t t) {
    state_.report_pending = relay_unanswered(t);
    state_.request_armed = true;
    state_.unanswered_latched = false;
    if (state_.unanswered.high) {
        state_.unanswered.since = t;
    }
}

bool StageStatus::relay_unanswered(uint64_t t) {
    settle(t);
    if (state_.report_pending) {
        state_.report_pending = false;
        return true;
    }

    const uint64_t filter = ticks(state_.unanswered_slow ? kUnansweredSeconds : kUnansweredFastSeconds);
    return state_.unanswered_latched || (state_.unanswered.high && t - state_.unanswered.since >= filter);
}

bool StageStatus::pump_open_load(uint64_t t) const {
    const TimedLevel& open_load = state_.open_load;
    const uint64_t filter = ticks(state_.open_load_slow_at_onset ? kOpenLoadSlowSeconds : kOpenLoadFastSeconds);
    if (open_load.high) {
        return t - open_load.since >= filter;
    }
    return open_load.last_high_ticks >= filter && t - open_load.since < ticks(kOpenLoadHoldSeconds);
}

bool StageStatus::pump_conducting(uint64_t t) const {
    const TimedLevel& current = state_.pump_current;
    const uint64_t on = ticks(kPumpConductingOnSeconds);
    if (current.high) {
        return t - current.since >= on;
    }
    return current.last_high_ticks >= on && t - current.since < ticks(kPumpConductingOffSeconds);
}

bool StageStatus::test_supply_loaded(uint64_t t) const {
    const TimedLevel& loaded = state_.loaded;
    if (state_.unanswered_latched) {
        return false;  // (measured: with bit 0 set a load of 30 ms does not show)
    }
    if (loaded.high) {
        return t - loaded.since >= ticks(kLoadedSeconds);
    }
    return loaded.last_high_ticks >= ticks(kLoadedSeconds) && t - loaded.since < ticks(kLoadedHoldSeconds);
}

bool StageStatus::test_supply_loaded_lately(uint64_t t) const {
    const TimedLevel& loaded = state_.loaded;
    return loaded.high || (loaded.last_high_ticks > 0 && t - loaded.since < ticks(kLoadedHoldSeconds));
}

void StageStatus::save(std::vector<uint8_t>& out) const {
    common::put_value(out, state_);
}

void StageStatus::load(const uint8_t*& in) {
    common::get_value(in, state_);
}

}  // namespace sim::mk60e5
