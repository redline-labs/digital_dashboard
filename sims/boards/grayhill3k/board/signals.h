// Everything on the keypad that has a name: the keys, which can be pressed, the indicators, the brightnesses, and what
// the CAN controller counted. The tables have the largest board's keys; a smaller one has the first of them.
#pragma once

#include <array>
#include <cstddef>
#include <string>

#include "common/signal.h"
#include "grayhill3k/board/keypad.h"

namespace sim::grayhill3k {

using Signal = common::Signal<Keypad>;

inline constexpr auto kKeyNames = common::indexed_names<kMaxKeys>("key[", "]");
// by key, then by indicator
inline constexpr auto kLedNames = [] {
    std::array<common::IndexedName, kMaxKeys * kIndicatorsPerKey> out{};
    for (size_t k = 0; k < out.size(); k++) {
        const common::IndexedName key("led[", k / kIndicatorsPerKey + 1, "].");
        out[k] = common::IndexedName(key.view(), k % kIndicatorsPerKey + 1);
    }
    return out;
}();

inline constexpr auto kKeySignals = [] {
    std::array<Signal, kMaxKeys> out{};
    for (size_t key = 0; key < out.size(); key++) {
        out[key] = {.name = kKeyNames[key].view(),
                    .unit = "",
                    .read = [](Keypad& k, size_t which) { return k.panel->key(which) ? 1.0 : 0.0; },
                    .which = key,
                    .write =
                        [](Keypad& k, size_t which, double value) {
                            k.panel->set_key(which, value != 0);
                            return std::string{};
                        },
                    .low = 0,
                    .high = 1,
                    .present = [](const Keypad& k, size_t which) { return which < k.panel->wiring().keys; }};
    }
    return out;
}();
inline constexpr auto kLedSignals = [] {
    std::array<Signal, kMaxKeys * kIndicatorsPerKey> out{};
    for (size_t led = 0; led < out.size(); led++) {
        out[led] = {.name = kLedNames[led].view(),
                    .unit = "",
                    .read =
                        [](Keypad& k, size_t which) {
                            return k.panel->lit(which / kIndicatorsPerKey, which % kIndicatorsPerKey) ? 1.0 : 0.0;
                        },
                    .which = led,
                    .present = [](const Keypad& k, size_t which) {
                        return which / kIndicatorsPerKey < k.panel->wiring().keys;
                    }};
    }
    return out;
}();

inline constexpr auto kSignals = common::joined(kKeySignals, kLedSignals, std::to_array<Signal>({
    {"indicator_brightness", "", [](Keypad& k, size_t) { return k.panel->indicator_brightness(); }},
    {"backlight", "", [](Keypad& k, size_t) { return k.panel->backlight(); }},
    {"can.bit_rate", "bit/s", [](Keypad& k, size_t) { return double(k.soc.can->bit_rate()); }},
    {"can.sent", "", [](Keypad& k, size_t) { return double(k.soc.can->frames_sent()); }},
    {"can.received", "", [](Keypad& k, size_t) { return double(k.soc.can->frames_received()); }},
    {"can.missed", "", [](Keypad& k, size_t) { return double(k.soc.can->frames_missed()); }},
}));
static_assert(common::signals_are_sound(kSignals));

}  // namespace sim::grayhill3k
