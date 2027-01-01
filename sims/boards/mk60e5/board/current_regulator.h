// The ASIC's current regulators: the response of a regulated valve's current (an inlet's or a USV's) to its setpoint.
//
// Configured (asic_registers.h, kRegulatorConfiguration) a step up is the full rail to a peak above the setpoint, then
// back to it and held; a step down ends at the setpoint from below. Not configured, a regulator holds less than its
// setpoint for a while and then lets go, down to a floor. The ripple of the PWM is not modelled.
//
// The parameters are fitted to a unit's read-back register, sampled every millisecond (November 2026), at 13.5 V
// unless they say otherwise; docs/sims/mk60e5-valves.md has the measurements.
#pragma once

#include <array>
#include <cstdint>

#include "mk60e5/board/coil_current.h"

namespace sim::mk60e5 {

inline constexpr double kRailVolts = 13.5;  // the supply the coils and regulators were measured at
inline constexpr double kMilliampsPerAmp = 1000.0;

// The read-back shows a current in counts of 400/51 mA (after its two lowest bits).
constexpr double counts_to_amps(double counts) {
    return counts * 400.0 / 51 / 1000;
}

// A curve of up to three points, linear between them and held beyond the ends. A logarithmic one is interpolated in the
// logarithm of the value, and goes on beyond the ends.
struct RegulatorCurve {
    int count = 0;
    std::array<double, 3> milliamps = {};
    std::array<double, 3> value = {};
    bool logarithmic = false;

    double at(double ma) const;
};

// A step is the change from the current there is to the setpoint. "Share": of the step, unless it says of what.
struct RegulatorParams {
    // ---- a step up from rest: full rail to the peak, the clamp down to the dip, a first-order settling
    RegulatorCurve overshoot = {};   // share, by the setpoint: the peak above the setpoint
    RegulatorCurve undershoot = {};  // share, by the setpoint: the dip below it
    double settle_seconds;
    // The overshoot at a rail V is that at kRailVolts times ((V - volts_at_0) / (kRailVolts - volts_at_0)) ^ power.
    double overshoot_volts_at_0 = 0;
    double overshoot_volts_power = 0;

    // overrun_tick_seconds > 0 (the inlets): no peak by share. The rise goes on past the setpoint until the regulator
    // takes over on a clock of its own, which starts with the drive: at its first tick at least overrun_after_seconds
    // past the crossing. A setpoint reached before the armature has moved: overrun_unpulled_seconds past it.
    // While the rail drives less than overrun_least_share times the setpoint it never takes over.
    double overrun_tick_seconds = 0;
    double overrun_phase_seconds = 0;
    double overrun_after_seconds = 0;
    double overrun_least_share = 0;
    double overrun_unpulled_seconds = 0;

    // approach_seconds > 0 (the USVs): the full rail only to the setpoint, then a first-order climb toward
    // approach_scale times the overshoot, as far as the peak.
    double approach_seconds = 0;
    double approach_scale = 1.5;

    // ---- a step up from a current of held_amps or more, the armature already in
    double held_amps = 0.2;
    RegulatorCurve overshoot_held = {};
    RegulatorCurve undershoot_held = {};
    double approach_held_seconds = 0;
    double approach_held_share = 0;  // where the approach takes over (0: at the setpoint)
    // The current stops for stall_seconds at stall_share, on a step of at most stall_max_step_amps (0: it does not).
    double stall_share = 0;
    double stall_seconds = 0;
    double stall_max_step_amps = 0;

    // ---- a step down, to undershoot_fall below the setpoint, then a settling up to it
    double undershoot_fall = 0;
    double settle_fall_seconds = 0.002;
    // fall_wait given (the inlets): the drive stops, and the read-back keeps its last reading while the current decays
    // with fall_tau_seconds. At the setpoint the drive starts again, and dips fall_dip_share of the setpoint below it.
    // To a setpoint under the minimum: off for fall_wait (seconds, by the step in mA), then up to the minimum.
    RegulatorCurve fall_wait = {};
    double fall_tau_seconds = 0;
    double fall_dip_share = 0;
    // Else (the USVs) three stages whatever the setpoint: toward the freewheel current with fall_fast_tau_seconds for
    // fall_fast_seconds; toward fall_slow_amps with fall_slow_seconds; from fall_tail_amps on toward the freewheel
    // current again with fall_tail_seconds.
    double fall_fast_seconds = 0;
    double fall_fast_tau_seconds = 0;
    double fall_slow_seconds = 0;
    double fall_slow_amps = 0;
    double fall_tail_amps = 0;
    double fall_tail_seconds = 0;

    // ---- low setpoints
    // The least current that a setpoint holds at kRailVolts; it is proportional to V - minimum_volts_at_0.
    double minimum_amps = 0;
    double minimum_volts_at_0 = 0;
    // A setpoint under this leaves the driver off, and the read-back after a step down at its last reading for good.
    double off_below_amps = 0;

    // ---- the armature (the inlets; dwell_seconds 0: none). The first rise of a drive stops at the coil's pull_in_amps
    // for dwell_seconds, and climbs from there toward climb_scale (V - climb_volts_at_0) / R with climb_seconds.
    double dwell_seconds = 0;
    double dwell_volts_at_0 = 0;       // the dwell is inversely proportional to V - dwell_volts_at_0
    double pull_in_amps_per_volt = 0;  // pull_in_amps is at kRailVolts
    double climb_scale = 1;
    double climb_volts_at_0 = 0;
    double climb_seconds = 0;

    // ---- not configured: held at unconfigured_gain times the setpoint until unconfigured_hold after the drive's
    // start, then the clamp over fade_drop of the way to the floor and a first-order decay over the rest
    double unconfigured_gain;
    RegulatorCurve unconfigured_hold = {};  // seconds, by the setpoint
    double floor_amps;
    double fade_drop = 0.72;
    double fade_seconds = 0.008;

    bool overruns() const {
        return overrun_tick_seconds > 0;
    }
    bool has_armature() const {
        return dwell_seconds > 0;
    }
    bool stops_to_fall() const {
        return fall_wait.count > 0;
    }
    double minimum_at(double volts) const;
};

// The rise from rest is the same at every setpoint, and the peak is where it has got to about 1.5 ms after crossing the
// setpoint: no share of the setpoint and no fixed delay fits all five setpoints measured, a clock of 1 ms from the
// drive's start does. Its tick is 0.1 ms into each millisecond so that a sample on the millisecond sees the rise before
// it, and the next one the drop.
inline constexpr RegulatorParams kInletRegulator = {
    .undershoot = {3, {500, 1000, 1500}, {0.0, 0.087, 0.079}},
    .settle_seconds = 0.0015,
    .overrun_tick_seconds = 0.001,
    .overrun_phase_seconds = 0.0001,
    .overrun_after_seconds = 0.00065,
    .overrun_least_share = 1.12,
    .overrun_unpulled_seconds = 0.0002,
    .overshoot_held = {2, {880, 1500}, {0.21, 0.23}},
    .undershoot_held = {2, {880, 1500}, {0.0, 0.12}},
    .undershoot_fall = 0.12,
    .settle_fall_seconds = 0.0015,
    .fall_wait = {3, {390, 743, 990}, {0.0033, 0.0035, 0.0042}},  // runs of one step differ by up to 1 ms
    .fall_tau_seconds = 0.00185,
    .fall_dip_share = 0.09,
    .minimum_amps = 54 * 400.0 / 51 / 4 / 1000,  // 54 counts of the read-back with its two lowest bits
    .minimum_volts_at_0 = 6.64,
    .off_below_amps = 0.059,  // 55 mA is off, 63 mA is not
    .dwell_seconds = 0.00081,
    .dwell_volts_at_0 = 3.7,
    .pull_in_amps_per_volt = 0.0333,
    .climb_scale = 4.05,
    .climb_volts_at_0 = 6.2,
    .climb_seconds = 0.025,
    .unconfigured_gain = 0.855,
    .unconfigured_hold = {2, {500, 1000}, {0.0278, 0.0085}, true},
    .floor_amps = counts_to_amps(13),
};

// Below 41 counts nothing of a fall is measured: the tail goes on at the slope it has there.
inline constexpr RegulatorParams kIsolationRegulator = {
    .overshoot = {3, {500, 1000, 1500}, {0.048, 0.079, 0.262}},
    .undershoot = {1, {500}, {0.0}},
    .settle_seconds = 0.0026,
    .overshoot_volts_at_0 = 4.75,
    .overshoot_volts_power = -1,
    .approach_seconds = 0.002,
    .approach_scale = 1.5,
    .overshoot_held = {2, {880, 1500}, {0.08, 0.19}},
    .undershoot_held = {1, {880}, {0.0}},
    .approach_held_seconds = 0.001,
    .approach_held_share = 0.68,
    .undershoot_fall = 0.08,
    .settle_fall_seconds = 0.0026,
    .fall_fast_seconds = 0.00032,
    .fall_fast_tau_seconds = 0.00215,
    .fall_slow_seconds = 0.0044,
    .fall_slow_amps = counts_to_amps(31.9),
    .fall_tail_amps = counts_to_amps(41),
    .fall_tail_seconds = 0.029,
    .unconfigured_gain = 0.89,
    .unconfigured_hold = {3, {500, 1000, 1500}, {0.0387, 0.0138, 0.0043}, true},
    .floor_amps = counts_to_amps(20),
};

// The front USV alone stalls on the way from 400 to 880 mA, for about 2 ms.
inline constexpr RegulatorParams kFrontIsolationRegulator = [] {
    RegulatorParams params = kIsolationRegulator;
    params.stall_share = 0.84;
    params.stall_seconds = 0.0012;
    params.stall_max_step_amps = 0.6;
    return params;
}();

enum class RegulatorPhase : uint8_t {
    Off,       // not driven: the next drive plans afresh
    Rise,      // the full rail up to the peak (or the held level; with an approach, up to the setpoint)
    Approach,  // the climb from the setpoint to the peak
    Dwell,     // the armature moving
    Drop,      // the clamp down to the dip
    Settle,    // the first-order way to the setpoint
    Fall,      // a USV's step down: its fast stage
    FallSlow,
    FallTail,
    FallWait,  // an inlet's step down: the drive stopped, the read-back keeping its last reading
    Overrun,   // an inlet's rise going on past the setpoint
    Steady,    // at the setpoint (a suction valve: at its level)
    Hold,      // not configured: at the reduced level
    FadeDrop,  // not configured: the clamp after the hold
    Fade,      // not configured: the decay to the floor
    Stall,
};

// Where a coil is in its response, and the plan made for it when its setpoint or configuration last changed.
// (A snapshot takes the bytes: no padding.)
struct RegulatorState {
    double planned_amps = 0;
    double peak_amps = 0;
    double dip_amps = 0;
    double stall_amps = 0;     // 0: no stall, or it is over
    double approach_amps = 0;  // where a held step's approach takes over (0: at the setpoint)
    double kept_amps = 0;      // FallWait: the reading that the read-back keeps
    double phase_left_seconds = 0;
    double driven_seconds = 0;  // since the drive's start
    RegulatorPhase phase = RegulatorPhase::Off;
    bool planned_configured = false;
    bool held_step = false;  // the plan is a step up from a held current
    bool fell = false;       // the plan is a step down
    std::array<uint8_t, 4> unused = {};
};

// What a regulated coil has to work with.
struct RegulatedDrive {
    const CoilParams& coil;  // with the resistance and the armature's level in effect
    const RegulatorParams& regulator;
    double setpoint_amps;
    bool configured;
    double volts;
    double rail_amps;  // what the rail drives through the coil
    double clamp_amps;
    double freewheel_amps;
};

// Takes the coil through its phases for dt seconds, driven, with the rail on.
void advance_regulated(RegulatorState& state, CoilPiece& piece, double dt, const RegulatedDrive& drive);

}  // namespace sim::mk60e5
