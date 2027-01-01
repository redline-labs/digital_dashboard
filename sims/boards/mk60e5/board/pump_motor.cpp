#include "mk60e5/board/pump_motor.h"

#include <algorithm>
#include <cmath>

namespace sim::mk60e5 {

void PumpMotor::set_fault(PumpFault fault) {
    state_.fault = fault;
    if (!turns()) {
        state_.speed = 0;
    }
}

void PumpMotor::advance(bool driven, double battery_volts, double dt) {
    const double battery = std::max(0.0, battery_volts);
    state_.amp_squared_seconds += driven ? amp_squared_seconds(battery, dt) : 0;
    state_.rms_seconds += dt;
    state_.filtered_volts = filtered_after(driven, battery, dt);
    if (turns()) {
        const double target = driven ? 1.0 : 0.0;
        const double tau = driven ? kPumpSpinUpSeconds : kPumpSpinDownSeconds;
        state_.speed = target + (state_.speed - target) * std::exp(-dt / tau);
    }
}

// Driven: the current falls with the speed's own exponential, its square twice as fast.
double PumpMotor::amp_squared_seconds(double battery_volts, double dt) const {
    const double standstill_amps = battery_volts / ohms();
    if (!turns()) {
        return standstill_amps * standstill_amps * dt;
    }

    const double start_amps = standstill_amps * (1 - state_.speed);
    return start_amps * start_amps * kPumpSpinUpSeconds / 2 * (1 - std::exp(-2 * dt / kPumpSpinUpSeconds));
}

// The terminal is settled + moving e^(-t/tau), the speed's exponential. The filter answers to each of the two, and what
// is left of its own start decays with its own time constant.
double PumpMotor::filtered_after(bool driven, double battery_volts, double dt) const {
    double settled = 0;
    double moving = kPumpFullSpeedVolts * state_.speed;
    if (driven) {
        const double standstill_drop = battery_volts / ohms() * kPumpSupplyOhms;
        settled = turns() ? battery_volts : battery_volts - standstill_drop;
        moving = turns() ? -standstill_drop * (1 - state_.speed) : 0;
    }

    const double tau = driven ? kPumpSpinUpSeconds : kPumpSpinDownSeconds;
    const double gain = tau / (tau - kPumpFilterSeconds);
    const double rest = state_.filtered_volts - settled - moving * gain;
    return settled + moving * gain * std::exp(-dt / tau) + rest * std::exp(-dt / kPumpFilterSeconds);
}

double PumpMotor::amps(bool driven, double battery_volts) const {
    return driven ? std::max(0.0, battery_volts * (1 - state_.speed)) / ohms() : 0;
}

double PumpMotor::terminal_volts(bool driven, double battery_volts) const {
    if (!driven) {
        return kPumpFullSpeedVolts * state_.speed;
    }
    return std::max(0.0, std::max(0.0, battery_volts) - amps(driven, battery_volts) * kPumpSupplyOhms);
}

double PumpMotor::take_rms_amps(double amps_now) {
    const double rms = state_.rms_seconds > 0 ? std::sqrt(state_.amp_squared_seconds / state_.rms_seconds) : amps_now;
    state_.amp_squared_seconds = 0;
    state_.rms_seconds = 0;
    return rms;
}

}  // namespace sim::mk60e5
