// The named values of a board (what is on an input, what a controller counted) as one constexpr table: how to read
// each, its unit, and for one that can be set how and between what. The debugger's names, the agent methods and
// `sim list --json` are all made from it.
#pragma once

#include <algorithm>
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
    // Null: every device of the board has it. Otherwise whether this one does (a keypad with fewer keys).
    bool (*present)(const Device& device, size_t which) = nullptr;

    constexpr SignalInfo info() const {
        return {name, unit, write != nullptr, low, high};
    }
};

// "out[" 7 "].v": the name of one of a row, made at compile time and kept where a Signal can point to it.
struct IndexedName {
    std::array<char, 32> text{};
    size_t size = 0;

    constexpr IndexedName() = default;
    constexpr IndexedName(std::string_view before, size_t index, std::string_view after = {}) {
        const auto put = [this](std::string_view s) {
            std::ranges::copy(s, text.begin() + std::ptrdiff_t(size));
            size += s.size();
        };
        std::array<char, 20> digits{};
        size_t at = digits.size();
        do {
            digits[--at] = char('0' + index % 10);
            index /= 10;
        } while (index != 0);
        put(before);
        put({digits.data() + at, digits.size() - at});
        put(after);
    }
    constexpr std::string_view view() const {
        return {text.data(), size};
    }
};
// before[1]after .. before[N]after, counted from `first`.
template <size_t N>
constexpr std::array<IndexedName, N> indexed_names(std::string_view before, std::string_view after, size_t first = 1) {
    std::array<IndexedName, N> out{};
    for (size_t k = 0; k < N; k++) {
        out[k] = IndexedName(before, first + k, after);
    }
    return out;
}

// Tables one after the other.
template <class Device, size_t... N>
constexpr std::array<Signal<Device>, (N + ...)> joined(const std::array<Signal<Device>, N>&... tables) {
    std::array<Signal<Device>, (N + ...)> all{};
    auto at = all.begin();
    ((at = std::ranges::copy(tables, at).out), ...);
    return all;
}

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
