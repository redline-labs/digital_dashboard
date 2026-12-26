// The named values of a board (what is on an input, what a controller counted) as one constexpr table: how to read
// each, its unit, and for one that can be set how and between what. The debugger's names, the agent methods and
// `sim list --json` are all made from it.
#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace sim::common {

struct SignalInfo {
    std::string_view name;  // "gate[1].pwm.hz"
    std::string_view unit;  // "V"; empty: a count, a ratio or bits
    bool settable = false;
    double low = 0;  // of a settable one, both included
    double high = 0;
};

// `which` is handed to the functions, so that a row of like inputs shares them.
template <class Device>
struct Signal {
    std::string_view name;
    std::string_view unit;
    // Without side effects, though a machine's peek is seldom const.
    double (*read)(Device& device, size_t which) = nullptr;
    size_t which = 0;
    // Null: it can only be read. Called with a value in the range; returns "" or why it cannot be done now.
    std::string (*write)(Device& device, size_t which, double value) = nullptr;
    double low = 0;
    double high = 0;

    constexpr SignalInfo info() const {
        return {name, unit, write != nullptr, low, high};
    }
};

template <class Device, size_t N>
constexpr std::array<SignalInfo, N> signal_infos(const std::array<Signal<Device>, N>& table) {
    std::array<SignalInfo, N> out{};
    for (size_t k = 0; k < N; k++) {
        out[k] = table[k].info();
    }
    return out;
}

// Every name is there once, can be read, and has a range if it can be set.
template <class Device, size_t N>
constexpr bool signals_are_sound(const std::array<Signal<Device>, N>& table) {
    for (size_t k = 0; k < N; k++) {
        const Signal<Device>& s = table[k];
        if (s.name.empty() || s.read == nullptr || (s.write != nullptr && !(s.low < s.high))) {
            return false;
        }
        for (size_t other = 0; other < k; other++) {
            if (table[other].name == s.name) {
                return false;
            }
        }
    }
    return true;
}

}  // namespace sim::common
