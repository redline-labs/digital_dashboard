// What the Black Box's analog inputs are and how they are scaled, by the name the simulator gives each.
//
// Read out of the running firmware, not off a schematic: each channel was moved alone, and the field that answered in the
// unit's own report (the serial "runtimes" reply, whose fields the vendor's tool names) says what it is; the scale is
// that field's value per count. The temperatures are the volts at the converter: the firmware has the sensor's curve.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace sim::blackbox {

struct AnalogInput {
    std::string_view name;
    uint8_t channel;
    double per_count;  // volts or amperes
    double rest;       // until it is set
};

inline constexpr double kVoltsPerCount = 5.0 / 4095;    // straight in
inline constexpr double kDividedPerCount = 10.5 / 2000;  // the supply and the enable inputs, through a divider

inline constexpr auto kAnalogInputs = std::to_array<AnalogInput>({
    {"supply.v", 4, kDividedPerCount, 12.0},
    {"sensor_supply.v", 10, 2.556 / 2000, 5.0},
    {"gate[1].position.v", 0, kVoltsPerCount, 0},
    {"gate[2].position.v", 1, kVoltsPerCount, 0},
    {"gate[1].enable.v", 6, kDividedPerCount, 0},
    {"gate[2].enable.v", 7, kDividedPerCount, 0},
    {"gate[1].temperature.v", 8, kVoltsPerCount, 0},
    {"gate[2].temperature.v", 9, kVoltsPerCount, 0},
    {"gate[1].current.a", 15, 0.01, 0},
    {"gate[2].current.a", 16, 0.01, 0},
    {"board.temperature.v", 5, kVoltsPerCount, 0},
});

constexpr bool channels_are_distinct() {
    uint32_t seen = 0;
    for (const AnalogInput& in : kAnalogInputs) {
        if (in.channel >= 22 || (seen >> in.channel & 1) != 0 || in.rest > in.per_count * 4095) {
            return false;
        }
        seen |= 1u << in.channel;
    }
    return true;
}
static_assert(channels_are_distinct());

constexpr const AnalogInput* find_analog(std::string_view name) {
    for (const AnalogInput& in : kAnalogInputs) {
        if (in.name == name) {
            return &in;
        }
    }
    return nullptr;
}

// The frequency input that is a gate's PWM input (gates count from 1): P2.8 is gate 1's, P2.7 gate 2's.
constexpr size_t pwm_input(size_t gate) {
    return gate == 1 ? 1 : 0;
}

}  // namespace sim::blackbox
