// The temperatures of the valve coils, of the ASIC's die and of the pump's driver stage, and the shutdowns that the
// hardware does by itself. Each is one first-order node, heated by the RMS currents of a step and cooled toward the
// ambient (the hydraulic block, the housing). Off until started; the coils' resistance then follows their temperature.
//
// Only the coil's node is measured. The die, the stage and the shutdowns are assumptions, typical for such hardware.
#pragma once

#include <array>
#include <cstdint>

#include "mk60e5/board/coil.h"

namespace sim::mk60e5 {

// Of a node against the ambient; its time constant is the product.
struct ThermalNode {
    double kelvin_per_watt;
    double joules_per_kelvin;
};
// Measured (November 2026): a front inlet held at 1600 mA for 55 s from cold (15.9 W, its resistance from the supply's
// power: +23 %, 60 K), then 19 pulses of 0.6 s over 3 minutes as it cooled. One node fits all of it within 1.0 K rms. A
// slower second stage, the hydraulic block warming, is not modelled: 24 K were left after the 3 minutes, this gives 10.
inline constexpr ThermalNode kCoilNode = {.kelvin_per_watt = 8, .joules_per_kelvin = 12.5};
inline constexpr ThermalNode kDieNode = {.kelvin_per_watt = 30, .joules_per_kelvin = 0.5};
inline constexpr ThermalNode kPumpStageNode = {.kelvin_per_watt = 15, .joules_per_kelvin = 1};

inline constexpr double kDieQuiescentWatts = 0.3;
inline constexpr double kDriverOnOhms = 0.2;  // each of the twelve low-side drivers, on the die
inline constexpr double kPumpStageOnOhms = 0.005;

// Off above trip_c, on again below reset_c.
struct ShutdownLimits {
    double trip_c;
    double reset_c;
};
inline constexpr ShutdownLimits kDieShutdown = {.trip_c = 170, .reset_c = 150};
inline constexpr ShutdownLimits kPumpStageShutdown = {.trip_c = 175, .reset_c = 155};

// Copper: R(T) = R(20 C) (1 + 0.0039 (T - 20)).
inline constexpr double kCopperPerKelvin = 0.0039;
inline constexpr double kCopperReferenceC = 20;

// (A snapshot takes the bytes: no padding.)
struct Thermal {
    double ambient_c = 25;
    std::array<double, SolenoidBank::kCount> coil_temp_c = {};
    double die_temp_c = 25;
    double stage_temp_c = 25;
    double coil_peak_c = 0;  // of all coils
    double die_peak_c = 0;
    double stage_peak_c = 0;
    uint32_t die_trips = 0;
    uint32_t stage_trips = 0;
    bool active = false;
    bool die_shutdown = false;    // the valve drivers are off
    bool stage_shutdown = false;  // the pump is
    std::array<uint8_t, 5> unused = {};

    void start(double ambient);
    // `dt` seconds with these RMS currents. Sets the coils' resistance in `bank`.
    void step(double dt, const std::array<double, SolenoidBank::kCount>& coil_amps, double pump_amps,
              SolenoidBank& bank);
};

}  // namespace sim::mk60e5
