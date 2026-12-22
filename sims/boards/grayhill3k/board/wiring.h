// What is wired to the ATmega32C1 on a Grayhill 3K keypad's board, per variant: the keys' inputs, the indicators' shift
// register and colour rows, the two PWM outputs. Structure only, as constexpr tables that static_asserts check; the
// firmware is the vendor's and is not in the tree.
//
// The keys pull their input low against the MCU's pull-ups. The 20-key board has more keys than pins: its last eight
// come through a parallel-in shift register.
//
// The indicators are three per key (the bits of CANopen object 0x6200), wired as a matrix: a serial-in shift register
// drives one line per key, low for lit, and three row lines pick which of a key's indicators that is. The register's
// shift and latch clocks are tied together, so its outputs run one clock behind what was shifted.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "atmega32c1/ports.h"

namespace sim::grayhill3k {

using atmega32c1::Pin;
using atmega32c1::Port;

inline constexpr size_t kMaxKeys = 20;
inline constexpr size_t kIndicatorsPerKey = 3;

inline constexpr uint8_t kNoKey = 0xFF;

// ---- what every variant shares
inline constexpr Pin kIndicatorData{Port::B, 1};
inline constexpr Pin kIndicatorClock{Port::B, 7};
inline constexpr std::array<Pin, kIndicatorsPerKey> kIndicatorRows{{{Port::D, 7}, {Port::D, 6}, {Port::D, 5}}};  // low: on
// OC1A (PD2) dims the indicators, lit while low; OC1B (PC1) the backlight, lit while high.
inline constexpr Pin kIndicatorPwm{Port::D, 2};
inline constexpr Pin kBacklightPwm{Port::C, 1};

inline constexpr std::array<Pin, 15> kKeyInputs{{{Port::B, 0},
                                                 {Port::B, 2},
                                                 {Port::B, 3},
                                                 {Port::B, 4},
                                                 {Port::B, 5},
                                                 {Port::B, 6},
                                                 {Port::C, 0},
                                                 {Port::C, 4},
                                                 {Port::C, 5},
                                                 {Port::C, 6},
                                                 {Port::C, 7},
                                                 {Port::D, 0},
                                                 {Port::D, 1},
                                                 {Port::D, 3},
                                                 {Port::D, 4}}};

// The 20-key board's parallel-in register, on what are key inputs elsewhere: it loads while `shift` is low, moves on
// `clock` rising, and gives input 19 first.
struct KeyRegister {
    Pin data{Port::D, 1};
    Pin shift{Port::D, 3};
    Pin clock{Port::D, 4};
    size_t first_input = 12;
    size_t inputs = 8;
};

// ---- the variants
struct Wiring {
    std::string_view name;
    size_t keys;                               // and inputs: each has one
    std::span<const uint8_t> key_of_input;     // from 0
    size_t direct_inputs;                      // the first of kKeyInputs
    std::optional<KeyRegister> key_register;   // the inputs after them
    size_t positions;                          // the indicator shift register's outputs in use
    std::span<const uint8_t> position_of_key;  // of the shift register: 0 is the bit shifted in last
    // the two keys whose first indicators are crossed on the board, or kNoKey
    std::array<uint8_t, 2> crossed_first{kNoKey, kNoKey};

    // The position of a key's indicator (0-2).
    constexpr size_t position(size_t key, size_t indicator) const {
        if (indicator == 0 && key == crossed_first[0]) {
            key = crossed_first[1];
        } else if (indicator == 0 && key == crossed_first[1]) {
            key = crossed_first[0];
        }
        return position_of_key[key];
    }
};

namespace detail {
inline constexpr std::array<uint8_t, 20> kIdentity{0,  1,  2,  3,  4,  5,  6,  7,  8,  9,
                                                   10, 11, 12, 13, 14, 15, 16, 17, 18, 19};
inline constexpr std::array<uint8_t, 12> kKeys12{7, 9, 11, 10, 1, 6, 8, 2, 4, 3, 5, 0};
inline constexpr std::array<uint8_t, 15> kKeys15{5, 0, 8, 4, 14, 7, 1, 9, 12, 13, 6, 2, 11, 3, 10};
inline constexpr std::array<uint8_t, 12> kPositions12{3, 7, 11, 2, 6, 10, 1, 5, 9, 0, 4, 8};
inline constexpr std::span<const uint8_t> kIdentitySpan{kIdentity};
}  // namespace detail

inline constexpr std::array<Wiring, 5> kVariants{{
    {.name = "8",
     .keys = 8,
     .key_of_input = detail::kIdentitySpan.first(8),
     .direct_inputs = 8,
     .key_register = std::nullopt,
     .positions = 8,
     .position_of_key = detail::kIdentitySpan.first(8)},
    {.name = "8b",
     .keys = 8,
     .key_of_input = detail::kIdentitySpan.first(8),
     .direct_inputs = 8,
     .key_register = std::nullopt,
     .positions = 8,
     .position_of_key = detail::kIdentitySpan.first(8),
     .crossed_first = {3, 6}},
    {.name = "12",
     .keys = 12,
     .key_of_input = detail::kKeys12,
     .direct_inputs = 12,
     .key_register = std::nullopt,
     .positions = 12,
     .position_of_key = detail::kPositions12},
    {.name = "15",
     .keys = 15,
     .key_of_input = detail::kKeys15,
     .direct_inputs = 15,
     .key_register = std::nullopt,
     .positions = 15,
     .position_of_key = detail::kIdentitySpan.first(15)},
    {.name = "20",
     .keys = 20,
     .key_of_input = detail::kIdentitySpan,
     .direct_inputs = 12,
     .key_register = KeyRegister{},
     .positions = 21,  // one output is not connected
     .position_of_key = detail::kIdentitySpan},
}};

constexpr const Wiring* find_variant(std::string_view name) {
    for (const Wiring& w : kVariants) {
        if (w.name == name) {
            return &w;
        }
    }
    return nullptr;
}

namespace detail {

// Each of 0..count-1 (or fewer, all below `count`) exactly once.
constexpr bool distinct_below(std::span<const uint8_t> values, size_t count) {
    uint32_t seen = 0;
    for (const uint8_t v : values) {
        if (v >= count || (seen >> v) & 1) {
            return false;
        }
        seen |= 1u << v;
    }
    return true;
}

constexpr bool consistent(const Wiring& w) {
    const size_t through_register = w.key_register ? w.key_register->inputs : 0;
    if (w.keys > kMaxKeys || w.key_of_input.size() != w.keys || w.position_of_key.size() != w.keys ||
        w.direct_inputs + through_register != w.keys || w.direct_inputs > kKeyInputs.size() || w.positions >= 32) {
        return false;
    }
    if (!distinct_below(w.key_of_input, w.keys) || !distinct_below(w.position_of_key, w.positions)) {
        return false;
    }
    // no pin does two things
    const auto taken = [&w](Pin pin) {
        for (size_t k = 0; k < w.direct_inputs; k++) {
            if (kKeyInputs[k] == pin) {
                return true;
            }
        }
        return false;
    };
    for (const Pin pin : {kIndicatorData, kIndicatorClock, kIndicatorRows[0], kIndicatorRows[1], kIndicatorRows[2],
                          kIndicatorPwm, kBacklightPwm}) {
        if (taken(pin)) {
            return false;
        }
    }
    if (w.key_register) {
        const KeyRegister& r = *w.key_register;
        return r.first_input == w.direct_inputs && r.inputs == 8 && !taken(r.data) && !taken(r.shift) && !taken(r.clock);
    }
    return true;
}

constexpr bool all_consistent() {
    for (const Wiring& w : kVariants) {
        if (!consistent(w)) {
            return false;
        }
    }
    return true;
}

}  // namespace detail

static_assert(detail::all_consistent());

}  // namespace sim::grayhill3k
