// The return pump's motor and its driver stage, which runs it from the battery, not from the valve rail.
//
// The speed, 0 to 1, follows the drive with a first-order lag. The battery less a back-EMF in proportion to the speed
// drives the current through the winding and the unit's path to it. The terminal is read through a first-order filter.
// Everything is integrated exactly over a piece of constant drive, so how often it is asked changes nothing.
#pragma once

#include <array>
#include <cstdint>

namespace sim::mk60e5 {

enum class PumpFault : uint8_t {
    Ok = 0,
    Stall = 1,  // the rotor is locked
    Short = 2,  // the terminals are shorted
    RunOn = 3,  // the stage's switch is shorted: the motor runs whatever the drive
    Open = 4,   // not connected: no current, it does not turn
};

// Assumed: the speed's time constants.
inline constexpr double kPumpSpinUpSeconds = 0.05;
inline constexpr double kPumpSpinDownSeconds = 0.3;
// Measured (November 2026). The stalled motor: 5.71 V at its terminal with 17.69 A. The unit's path from the battery's
// measuring point to the terminal: a locked rotor's terminal is at 0.85 to 0.885 of the battery, over five runs at 12,
// 15 and 18 A. What lies outside the unit is not modelled: the battery is ideal.
inline constexpr double kPumpMotorOhms = 0.32;
inline constexpr double kPumpShortedOhms = 0.03;  // assumed
inline constexpr double kPumpSupplyOhms = 0.048;
inline constexpr double kPumpFilterSeconds = 0.00074;  // 0.72 to 0.76 ms over the five runs
// The undriven motor's terminal at full speed: 736 counts at 66.5 counts per volt. Not measured.
inline constexpr double kPumpFullSpeedVolts = 736.0 / 66.5;

class PumpMotor {
   public:
    PumpFault fault() const {
        return state_.fault;
    }
    // A rotor that cannot turn stands at once.
    void set_fault(PumpFault fault);

    // The state changes only here: `dt` seconds of constant drive.
    void advance(bool driven, double battery_volts, double dt);
    double speed() const {
        return state_.speed;
    }
    double amps(bool driven, double battery_volts) const;
    double terminal_volts(bool driven, double battery_volts) const;
    double filtered_volts() const {
        return state_.filtered_volts;
    }

    // The RMS current since the last call, `amps_now` if no time has passed.
    double take_rms_amps(double amps_now);

    // (A snapshot takes the bytes: no padding.)
    struct State {
        double speed = 0;
        double filtered_volts = 0;
        double amp_squared_seconds = 0;  // since the last take_rms_amps()
        double rms_seconds = 0;
        PumpFault fault = PumpFault::Ok;
        std::array<uint8_t, 7> unused = {};
    };
    const State& state() const {
        return state_;
    }
    void restore(const State& state) {
        state_ = state;
    }

   private:
    bool turns() const {
        return state_.fault != PumpFault::Stall && state_.fault != PumpFault::Short;
    }
    double ohms() const {
        return (state_.fault == PumpFault::Short ? kPumpShortedOhms : kPumpMotorOhms) + kPumpSupplyOhms;
    }
    double amp_squared_seconds(double battery_volts, double dt) const;
    double filtered_after(bool driven, double battery_volts, double dt) const;

    State state_;
};

}  // namespace sim::mk60e5
