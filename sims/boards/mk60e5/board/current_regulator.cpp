#include "mk60e5/board/current_regulator.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>

namespace sim::mk60e5 {

namespace {

// Within this of its setpoint a settling coil is at it: 0.05 counts of the read-back.
constexpr double kSettledAmps = 1e-4;
// The dwell at a rail near the voltage where it would never end is that at this much above it.
constexpr double kMinDwellHeadroomVolts = 1.0;
// A peak beyond what the rail drives, with the setpoint within it, is this share of the way from the setpoint to there:
// at 10 V a USV set to 1600 mA still reads the read-back's top.
constexpr double kPeakHeadroomShare = 0.8;
// An overrun ends by its time, so its level is one that it gets to only when it lasts for good.
constexpr double kOverrunLevelShare = 0.999;
// A piece of a millisecond goes through five phases at most.
constexpr int kMaxPhasesPerPiece = 16;

// What the current does until its phase ends: by reaching `hold`, which begins `next`, or by time.
struct Segment {
    double asymptote;
    double tau;
    double hold = kNoLevel;
    RegulatorPhase next = RegulatorPhase::Off;
};

// Phases that last for RegulatorState::phase_left_seconds.
bool timed(RegulatorPhase phase) {
    switch (phase) {
        case RegulatorPhase::Dwell:
        case RegulatorPhase::Fall:
        case RegulatorPhase::FallWait:
        case RegulatorPhase::Overrun:
        case RegulatorPhase::Stall: return true;
        case RegulatorPhase::Off:
        case RegulatorPhase::Rise:
        case RegulatorPhase::Approach:
        case RegulatorPhase::Drop:
        case RegulatorPhase::Settle:
        case RegulatorPhase::FallSlow:
        case RegulatorPhase::FallTail:
        case RegulatorPhase::Steady:
        case RegulatorPhase::Hold:
        case RegulatorPhase::FadeDrop:
        case RegulatorPhase::Fade: return false;
    }
    return false;
}

// Phases that a rail too low for the setpoint ends: the regulator is full on.
bool needs_headroom(RegulatorPhase phase) {
    switch (phase) {
        case RegulatorPhase::Approach:
        case RegulatorPhase::Drop:
        case RegulatorPhase::Settle:
        case RegulatorPhase::Fall:
        case RegulatorPhase::FallSlow:
        case RegulatorPhase::FallTail:
        case RegulatorPhase::FallWait:
        case RegulatorPhase::Overrun:
        case RegulatorPhase::Steady: return true;
        case RegulatorPhase::Off:
        case RegulatorPhase::Rise:
        case RegulatorPhase::Dwell:
        case RegulatorPhase::Hold:
        case RegulatorPhase::FadeDrop:
        case RegulatorPhase::Fade:
        case RegulatorPhase::Stall: return false;
    }
    return false;
}

class Response {
   public:
    Response(RegulatorState& state, CoilPiece& piece, const RegulatedDrive& drive)
        : state_(state),
          piece_(piece),
          drive_(drive),
          reg_(drive.regulator),
          tau_(drive.coil.henries / drive.coil.ohms) {
        const double setpoint = drive.setpoint_amps;
        const double minimum = reg_.minimum_at(drive.volts);
        below_minimum_ = setpoint > 0 && setpoint < minimum;
        off_ = setpoint > 0 && setpoint < reg_.off_below_amps;
        target_ = setpoint > 0 && !off_ ? std::max(setpoint, minimum) : 0.0;
        unconfigured_level_ = reg_.unconfigured_gain * target_;
    }

    void advance(double dt);

   private:
    // ---- the plan
    void plan();
    void plan_rise();
    void plan_fall();
    double overshoot_share(double milliamps) const;

    // ---- the phases. None: the coil has gone to another phase without any time passing.
    using MaybeSegment = std::optional<Segment>;
    MaybeSegment segment();
    MaybeSegment go(RegulatorPhase phase) {
        state_.phase = phase;
        return std::nullopt;
    }
    Segment constant() const {
        return {.asymptote = piece_.amps, .tau = tau_, .next = state_.phase};
    }
    MaybeSegment rise();
    Segment rise_toward(double level, RegulatorPhase then) const;
    MaybeSegment approach() const;
    MaybeSegment overrun();
    MaybeSegment drop();
    MaybeSegment settle();
    MaybeSegment fall();
    MaybeSegment fall_slow();
    MaybeSegment fall_wait();
    MaybeSegment hold() const;
    void let_go();

    void enter(RegulatorPhase phase);
    double dwell_seconds() const;
    double climb_ratio() const;
    double overrun_seconds() const;
    bool holding() const {
        return state_.phase == RegulatorPhase::Hold ||
               (state_.phase == RegulatorPhase::Dwell && !state_.planned_configured);
    }
    RegulatorPhase after_peak() const {
        return state_.dip_amps < target_ ? RegulatorPhase::Drop : RegulatorPhase::Settle;
    }
    RegulatorPhase after_fall() const {
        return state_.dip_amps < target_ ? RegulatorPhase::Settle : RegulatorPhase::Steady;
    }

    RegulatorState& state_;
    CoilPiece& piece_;
    const RegulatedDrive& drive_;
    const RegulatorParams& reg_;
    double tau_;
    double target_;       // what the regulator makes of the setpoint
    bool below_minimum_;  // the setpoint is under the least current, which is the target instead
    bool off_;            // ... and so low that the driver stays off: the target is 0
    double unconfigured_level_;
};

// ---------------------------------------------------------------------- the plan

double Response::overshoot_share(double milliamps) const {
    const double share = reg_.overshoot.at(milliamps);
    if (drive_.volts <= reg_.overshoot_volts_at_0) {
        return share;
    }

    const double ratio = (drive_.volts - reg_.overshoot_volts_at_0) / (kRailVolts - reg_.overshoot_volts_at_0);
    return share * std::pow(ratio, reg_.overshoot_volts_power);
}

void Response::plan() {
    if (state_.phase == RegulatorPhase::Off) {
        state_.driven_seconds = 0;
    }

    state_.planned_amps = target_;
    state_.planned_configured = drive_.configured;
    if (!drive_.configured) {
        // (one that has let go stays so for the rest of the drive)
        const bool let_go = state_.phase == RegulatorPhase::FadeDrop || state_.phase == RegulatorPhase::Fade;
        if (!let_go && state_.phase != RegulatorPhase::Dwell) {
            state_.phase = RegulatorPhase::Hold;
        }
        return;
    }

    state_.fell = target_ < piece_.amps;
    if (target_ > piece_.amps) {
        plan_rise();
    } else if (target_ < piece_.amps) {
        plan_fall();
    } else {
        state_.phase = RegulatorPhase::Steady;
    }
}

void Response::plan_rise() {
    const double amps = piece_.amps;
    const double step = target_ - amps;
    const double milliamps = target_ * kMilliampsPerAmp;
    const bool held = amps >= reg_.held_amps;
    state_.held_step = held;

    const double over = held ? reg_.overshoot_held.at(milliamps) : overshoot_share(milliamps);
    state_.peak_amps = target_ + over * step;
    if (state_.peak_amps >= drive_.rail_amps && target_ < drive_.rail_amps) {
        state_.peak_amps = target_ + kPeakHeadroomShare * (drive_.rail_amps - target_);
    }

    state_.dip_amps = target_ - (held ? reg_.undershoot_held : reg_.undershoot).at(milliamps) * step;
    state_.approach_amps = held && reg_.approach_held_share > 0 ? amps + reg_.approach_held_share * step : 0;
    const bool stalls = held && reg_.stall_share > 0 && step <= reg_.stall_max_step_amps;
    state_.stall_amps = stalls ? amps + reg_.stall_share * step : 0;

    if (held) {
        piece_.pulled_in = true;
    }
    if (held || state_.phase != RegulatorPhase::Dwell) {
        state_.phase = RegulatorPhase::Rise;
    }
}

void Response::plan_fall() {
    const double step = piece_.amps - target_;
    state_.dip_amps = std::max(0.0, target_ - reg_.undershoot_fall * step);
    if (!reg_.stops_to_fall()) {
        state_.phase = RegulatorPhase::Fall;
        state_.phase_left_seconds = reg_.fall_fast_seconds;
        return;
    }

    if (!below_minimum_) {
        state_.dip_amps = target_ * (1 - reg_.fall_dip_share);
    }
    state_.phase = RegulatorPhase::FallWait;
    state_.kept_amps = piece_.amps;
    state_.phase_left_seconds = off_ ? kInfinity : reg_.fall_wait.at(step * kMilliampsPerAmp);
}

// ---------------------------------------------------------------------- the rise

double Response::dwell_seconds() const {
    const double headroom = std::max(drive_.volts - reg_.dwell_volts_at_0, kMinDwellHeadroomVolts);
    return reg_.dwell_seconds * ((kRailVolts - reg_.dwell_volts_at_0) / headroom);
}

// The climb's asymptote is not proportional to the rail: what it is relative to that, 1 at kRailVolts.
double Response::climb_ratio() const {
    if (drive_.volts <= reg_.climb_volts_at_0) {
        return 0;
    }

    return (kRailVolts * (drive_.volts - reg_.climb_volts_at_0)) /
           (drive_.volts * (kRailVolts - reg_.climb_volts_at_0));
}

// From the setpoint, just crossed, to where the regulator takes over.
double Response::overrun_seconds() const {
    if (!piece_.pulled_in) {
        return reg_.overrun_unpulled_seconds;
    }
    if (reg_.overrun_least_share * target_ >= drive_.rail_amps) {
        return kInfinity;
    }

    const double tick = reg_.overrun_tick_seconds;
    const double earliest = state_.driven_seconds + reg_.overrun_after_seconds - reg_.overrun_phase_seconds;
    const double at = std::ceil(earliest / tick) * tick + reg_.overrun_phase_seconds;
    return at - state_.driven_seconds;
}

// The full rail up to `level`: the coil's own rise, which an armature that has still to move interrupts, and the climb
// once it has moved.
Segment Response::rise_toward(double level, RegulatorPhase then) const {
    const double rail_amps = drive_.rail_amps;
    if (level >= rail_amps) {
        return {.asymptote = rail_amps, .tau = tau_, .next = then};
    }

    if (reg_.has_armature() && !piece_.pulled_in && drive_.coil.pull_in_amps < level) {
        return {.asymptote = rail_amps, .tau = tau_, .hold = drive_.coil.pull_in_amps, .next = RegulatorPhase::Dwell};
    }

    if (reg_.has_armature() && piece_.pulled_in) {
        const double climb_amps = reg_.climb_scale * rail_amps * climb_ratio();
        if (climb_amps > level) {
            return {.asymptote = climb_amps, .tau = reg_.climb_seconds, .hold = level, .next = then};
        }
    }

    return {.asymptote = rail_amps, .tau = tau_, .hold = level, .next = then};
}

Response::MaybeSegment Response::rise() {
    if (reg_.overruns() && !state_.held_step) {
        return rise_toward(target_, RegulatorPhase::Overrun);
    }

    // (a peak beyond the rail: none)
    const double top = state_.peak_amps < drive_.rail_amps ? state_.peak_amps : target_;
    const bool peaks = top > target_;
    if (reg_.approach_seconds > 0 && peaks) {
        const double approach_from = state_.approach_amps > 0 ? state_.approach_amps : target_;
        if (piece_.amps >= approach_from) {
            return go(RegulatorPhase::Approach);
        }
        return rise_toward(approach_from, RegulatorPhase::Approach);
    }

    return rise_toward(std::max(top, target_), peaks ? after_peak() : RegulatorPhase::Steady);
}

Response::MaybeSegment Response::approach() const {
    Segment segment = {
        .asymptote = target_ + reg_.approach_scale * (state_.peak_amps - target_),
        .tau = state_.held_step ? reg_.approach_held_seconds : reg_.approach_seconds,
        .hold = state_.peak_amps,
        .next = after_peak(),
    };
    if (state_.stall_amps > piece_.amps && state_.stall_amps < state_.peak_amps) {
        segment.hold = state_.stall_amps;
        segment.next = RegulatorPhase::Stall;
    }
    return segment;
}

Response::MaybeSegment Response::overrun() {
    if (state_.phase_left_seconds <= 0) {
        state_.peak_amps = piece_.amps;
        return go(after_peak());
    }

    // What the rail drives ends the rise, and so does an armature that has still to move: it holds the current for
    // longer than what is left of such an overrun.
    const double rail_level = kOverrunLevelShare * drive_.rail_amps;
    const double level = piece_.pulled_in ? rail_level : std::min(rail_level, drive_.coil.pull_in_amps);
    return piece_.amps >= level ? constant() : rise_toward(level, RegulatorPhase::Overrun);
}

// ---------------------------------------------------------------------- to the setpoint

Response::MaybeSegment Response::drop() {
    if (state_.dip_amps >= piece_.amps) {
        return go(RegulatorPhase::Settle);
    }
    return Segment{
        .asymptote = drive_.clamp_amps, .tau = tau_, .hold = state_.dip_amps, .next = RegulatorPhase::Settle};
}

Response::MaybeSegment Response::settle() {
    if (std::abs(piece_.amps - target_) <= kSettledAmps) {
        piece_.amps = target_;
        return go(RegulatorPhase::Steady);
    }
    return Segment{.asymptote = target_,
                   .tau = state_.fell ? reg_.settle_fall_seconds : reg_.settle_seconds,
                   .hold = piece_.amps < target_ ? target_ - kSettledAmps : target_ + kSettledAmps,
                   .next = RegulatorPhase::Steady};
}

Response::MaybeSegment Response::fall() {
    if (state_.phase_left_seconds <= 0) {
        return go(RegulatorPhase::FallSlow);
    }
    return Segment{.asymptote = drive_.freewheel_amps,
                   .tau = reg_.fall_fast_tau_seconds,
                   .hold = state_.dip_amps,
                   .next = after_fall()};
}

Response::MaybeSegment Response::fall_slow() {
    if (piece_.amps <= reg_.fall_tail_amps) {
        return go(RegulatorPhase::FallTail);
    }
    return Segment{.asymptote = reg_.fall_slow_amps,
                   .tau = reg_.fall_slow_seconds,
                   .hold = std::max(state_.dip_amps, reg_.fall_tail_amps),
                   .next = state_.dip_amps < reg_.fall_tail_amps ? RegulatorPhase::FallTail : after_fall()};
}

Response::MaybeSegment Response::fall_wait() {
    if (!below_minimum_) {
        if (piece_.amps <= target_) {
            return go(RegulatorPhase::Drop);
        }
        return Segment{.asymptote = 0, .tau = reg_.fall_tau_seconds, .hold = target_, .next = RegulatorPhase::Drop};
    }

    if (state_.phase_left_seconds <= 0) {
        return go(RegulatorPhase::Drop);
    }
    if (piece_.amps <= 0) {
        return constant();
    }
    // (the coil discharges into the rail)
    return Segment{.asymptote = -drive_.rail_amps, .tau = tau_, .hold = 0, .next = RegulatorPhase::FallWait};
}

// ---------------------------------------------------------------------- not configured

Response::MaybeSegment Response::hold() const {
    if (piece_.amps < unconfigured_level_) {
        return rise_toward(unconfigured_level_, RegulatorPhase::Hold);
    }
    if (piece_.amps > unconfigured_level_) {
        return Segment{
            .asymptote = drive_.freewheel_amps, .tau = tau_, .hold = unconfigured_level_, .next = RegulatorPhase::Hold};
    }
    return constant();
}

void Response::let_go() {
    const double floor = std::min(reg_.floor_amps, unconfigured_level_);
    state_.peak_amps = floor;  // (what the fade goes to)
    state_.dip_amps = floor + reg_.fade_drop * (piece_.amps - floor);
    state_.phase = piece_.amps > state_.dip_amps ? RegulatorPhase::FadeDrop : RegulatorPhase::Fade;
}

// ---------------------------------------------------------------------- the phases in turn

Response::MaybeSegment Response::segment() {
    switch (state_.phase) {
        case RegulatorPhase::Off:
        case RegulatorPhase::Steady: return constant();
        case RegulatorPhase::Rise: return rise();
        case RegulatorPhase::Approach: return approach();
        case RegulatorPhase::Overrun: return overrun();
        case RegulatorPhase::Dwell:
            if (state_.phase_left_seconds <= 0) {
                piece_.pulled_in = true;
                return go(state_.planned_configured ? RegulatorPhase::Rise : RegulatorPhase::Hold);
            }
            return constant();
        case RegulatorPhase::Drop: return drop();
        case RegulatorPhase::Settle: return settle();
        case RegulatorPhase::Fall: return fall();
        case RegulatorPhase::FallSlow: return fall_slow();
        case RegulatorPhase::FallTail:
            return Segment{.asymptote = drive_.freewheel_amps,
                           .tau = reg_.fall_tail_seconds,
                           .hold = state_.dip_amps,
                           .next = after_fall()};
        case RegulatorPhase::FallWait: return fall_wait();
        case RegulatorPhase::Hold: return hold();
        case RegulatorPhase::FadeDrop:
            return Segment{
                .asymptote = drive_.clamp_amps, .tau = tau_, .hold = state_.dip_amps, .next = RegulatorPhase::Fade};
        case RegulatorPhase::Fade: return Segment{.asymptote = state_.peak_amps, .tau = reg_.fade_seconds};
        case RegulatorPhase::Stall:
            if (state_.phase_left_seconds <= 0) {
                state_.stall_amps = 0;
                return go(RegulatorPhase::Approach);
            }
            return constant();
    }
    return constant();
}

// The phase that begins where a segment reached its level.
void Response::enter(RegulatorPhase phase) {
    if (phase == RegulatorPhase::Dwell) {
        state_.phase_left_seconds = dwell_seconds();
    } else if (phase == RegulatorPhase::Stall) {
        state_.phase_left_seconds = reg_.stall_seconds;
    } else if (phase == RegulatorPhase::Overrun && state_.phase != RegulatorPhase::Overrun) {
        state_.phase_left_seconds = overrun_seconds();
    } else if (phase == RegulatorPhase::Steady) {
        piece_.amps = target_;
    }
    state_.phase = phase;
}

void Response::advance(double dt) {
    if (state_.phase == RegulatorPhase::Off || target_ != state_.planned_amps ||
        drive_.configured != state_.planned_configured) {
        plan();
    }

    const double hold_seconds = drive_.configured ? kInfinity : reg_.unconfigured_hold.at(target_ * kMilliampsPerAmp);
    double left = dt;
    for (int pass = 0; pass < kMaxPhasesPerPiece && left > 0; pass++) {
        double limit = left;
        if (holding()) {
            const double hold_left = hold_seconds - state_.driven_seconds;
            if (hold_left <= 0) {
                let_go();
                continue;
            }
            limit = std::min(limit, hold_left);
        }

        if (needs_headroom(state_.phase) && target_ >= drive_.rail_amps) {
            state_.phase = RegulatorPhase::Rise;
        }

        const std::optional<Segment> now = segment();
        if (!now) {
            continue;
        }

        const bool by_time = timed(state_.phase) && !(state_.phase == RegulatorPhase::FallWait && !below_minimum_);
        if (by_time) {
            limit = std::min(limit, state_.phase_left_seconds);
        }

        const double to_hold =
            std::isnan(now->hold) ? kInfinity : time_to_level(piece_.amps, now->asymptote, now->tau, now->hold);
        const double seconds = std::min(limit, to_hold);
        piece_.integrate(now->asymptote, now->hold, now->tau, seconds, drive_.coil);
        state_.driven_seconds += seconds;
        left -= seconds;
        if (timed(state_.phase)) {
            state_.phase_left_seconds -= seconds;
        }
        if (seconds == to_hold) {
            enter(now->next);
        }
    }

    if (left > 0) {  // (not reached: each phase ends within the passes)
        piece_.integrate_constant(left);
        state_.driven_seconds += left;
    }
}

}  // namespace

double RegulatorCurve::at(double ma) const {
    if (count <= 1) {
        return value[0];
    }

    const size_t last = size_t(count) - 1;
    if (!logarithmic && ma <= milliamps[0]) {
        return value[0];
    }
    if (!logarithmic && ma >= milliamps[last]) {
        return value[last];
    }

    size_t i = 0;
    while (i + 1 < last && ma > milliamps[i + 1]) {
        i++;
    }

    const auto scaled = [&](double v) { return logarithmic ? std::log(v) : v; };
    const double y = scaled(value[i]) + (scaled(value[i + 1]) - scaled(value[i])) * (ma - milliamps[i]) /
                                            (milliamps[i + 1] - milliamps[i]);
    return logarithmic ? std::exp(y) : y;
}

double RegulatorParams::minimum_at(double volts) const {
    return std::max(0.0, minimum_amps * (volts - minimum_volts_at_0) / (kRailVolts - minimum_volts_at_0));
}

void advance_regulated(RegulatorState& state, CoilPiece& piece, double dt, const RegulatedDrive& drive) {
    Response(state, piece, drive).advance(dt);
}

}  // namespace sim::mk60e5
