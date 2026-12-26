// Everything on the Black Box that has a name: the inputs, which can be set, what the CAN controller counted, and the
// ports. The analog inputs come from the wiring table.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>

#include "blackbox/board/blackbox.h"
#include "common/signal.h"

namespace sim::blackbox {

using Signal = common::Signal<Blackbox>;

constexpr Signal analog_signal(size_t index) {
    const AnalogInput& input = kAnalogInputs[index];
    return {.name = input.name,
            .unit = input.name.ends_with(".a") ? "A" : "V",
            .read = [](Blackbox& box, size_t which) { return box.analog(kAnalogInputs[which]); },
            .which = index,
            .write =
                [](Blackbox& box, size_t which, double value) {
                    box.set_analog(kAnalogInputs[which], value);
                    return std::string{};
                },
            .low = 0,
            .high = input.per_count * 4095};
}

// A gate's PWM input: its frequency (0: no signal, low) and the share of the time it is high.
constexpr Signal pwm_hz(std::string_view name, size_t gate) {
    return {.name = name,
            .unit = "Hz",
            .read = [](Blackbox& box, size_t input) { return box.frequency->hz(input); },
            .which = pwm_input(gate),
            .write = [](Blackbox& box, size_t input, double hz) { return box.set_pwm(input, hz, box.frequency->duty(input)); },
            .low = 0,
            .high = kMaxFrequency};
}
constexpr Signal pwm_duty(std::string_view name, size_t gate) {
    return {.name = name,
            .unit = "",
            .read = [](Blackbox& box, size_t input) { return box.frequency->duty(input); },
            .which = pwm_input(gate),
            .write =
                [](Blackbox& box, size_t input, double duty) {
                    return box.frequency->hz(input) > 0 ? box.set_pwm(input, box.frequency->hz(input), duty)
                                                        : std::string("the input has no signal; set its frequency first");
                },
            .low = 0,
            .high = 1};
}

constexpr Signal port_register(std::string_view name, size_t address) {
    return {.name = name,
            .unit = "",
            .read = [](Blackbox& box, size_t at) { return double(box.m().peek16(uint32_t(at))); },
            .which = address};
}

inline constexpr auto kSignals = [] {
    constexpr auto kOthers = std::to_array<Signal>({
        pwm_hz("gate[1].pwm.hz", 1),
        pwm_duty("gate[1].pwm.duty", 1),
        pwm_hz("gate[2].pwm.hz", 2),
        pwm_duty("gate[2].pwm.duty", 2),
        {"can.bit_rate", "bit/s", [](Blackbox& box, size_t) { return double(box.soc.can->bit_rate(0)); }},
        {"can.sent", "", [](Blackbox& box, size_t) { return double(box.soc.can->frames_sent(0)); }},
        {"can.received", "", [](Blackbox& box, size_t) { return double(box.soc.can->frames_received(0)); }},
        {"can.missed", "", [](Blackbox& box, size_t) { return double(box.soc.can->frames_missed(0)); }},
        port_register("P2_IN", 0xFF84),
        port_register("P5_IN", 0xFF8A),
        port_register("P6_IN", 0xFF8C),
        port_register("P10_IN", 0xFF94),
        port_register("P2_OUT", 0xFFA6),
        port_register("P6_OUT", 0xFFAE),
        port_register("P10_OUT", 0xFFB6),
    });
    std::array<Signal, kAnalogInputs.size() + kOthers.size()> all{};
    for (size_t k = 0; k < kAnalogInputs.size(); k++) {
        all[k] = analog_signal(k);
    }
    std::ranges::copy(kOthers, all.begin() + kAnalogInputs.size());
    return all;
}();
static_assert(common::signals_are_sound(kSignals));

}  // namespace sim::blackbox
