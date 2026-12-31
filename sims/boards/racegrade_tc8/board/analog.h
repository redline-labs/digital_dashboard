// The analog side of a TC8: a type K thermocouple with its amplifier, and the thermistor on the board.
//
// The amplifier compensates the cold junction itself (what the firmware reports does not move with the board sensor). Its
// gain and offset, and the thermistor's values, are round numbers fitted to what one unit reports for given voltages:
// within 2 degrees from 0 to 1000. A unit's own calibration is in its flash.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace sim::racegrade_tc8 {

inline constexpr double kVref = 5.0;

// Millivolts of a type K thermocouple against 0 degrees C: the ITS-90 reference function (NIST Monograph 175), and
// below 0, where the amplifier's output is at ground anyway, its slope there.
inline double type_k_millivolts(double celsius) {
    if (celsius < 0) {
        return celsius * 0.0394;
    }
    constexpr std::array<double, 10> kC{-0.176004136860e-01, 0.389212049750e-01,  0.185587700320e-04, -0.994575928740e-07,
                                        0.318409457190e-09,  -0.560728448890e-12, 0.560750590590e-15, -0.320207200030e-18,
                                        0.971511471520e-22,  -0.121047212750e-25};
    double sum = 0;
    for (size_t k = kC.size(); k-- > 0;) {
        sum = sum * celsius + kC[k];
    }
    const double off = celsius - 126.9686;
    return sum + 0.1185976 * std::exp(-0.1183432e-03 * off * off);
}

inline constexpr double kAmplifierGain = 94.7;       // V/V
inline constexpr double kAmplifierOffset = 0.015;    // V
// Where the output stops. With nothing connected it is there: the maker says an open input reads 1050 to 1250 degrees.
inline constexpr double kAmplifierTop = 4.5;

inline double amplifier_volts(double celsius) {
    return std::clamp(kAmplifierOffset + kAmplifierGain * type_k_millivolts(celsius) / 1000, 0.0, kAmplifierTop);
}

// 10 k at 25 degrees C, B = 3435 K, from a 2.2 k pull-up to the reference.
inline double board_sensor_volts(double celsius) {
    const double kelvin = std::max(celsius, -100.0) + 273.15;
    const double ohms = 10'000 * std::exp(3435 * (1 / kelvin - 1 / 298.15));
    return kVref * ohms / (ohms + 2200);
}

}  // namespace sim::racegrade_tc8
