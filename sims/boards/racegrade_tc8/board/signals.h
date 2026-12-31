// Everything on the TC8 that has a name: what is on its inputs, which can be set, and what the CAN controller and the
// flash counted.
#pragma once

#include <array>
#include <cstddef>
#include <string>

#include "common/signal.h"
#include "racegrade_tc8/board/tc8.h"

namespace sim::racegrade_tc8 {

using Signal = common::Signal<Tc8>;

inline constexpr auto kTemperatureNames = common::indexed_names<kThermocouples>("tc[", "].c");
inline constexpr auto kOpenNames = common::indexed_names<kThermocouples>("tc[", "].open");
inline constexpr auto kVoltNames = common::indexed_names<kThermocouples>("tc[", "].v");

inline constexpr auto kThermocoupleSignals = [] {
    std::array<Signal, 3 * kThermocouples> out{};
    for (size_t k = 0; k < kThermocouples; k++) {
        out[k] = {.name = kTemperatureNames[k].view(),
                  .unit = "C",
                  .read = [](Tc8& t, size_t which) { return t.inputs->celsius[which]; },
                  .which = k,
                  .write =
                      [](Tc8& t, size_t which, double value) {
                          t.inputs->celsius[which] = value;
                          return std::string{};
                      },
                  .low = -270,
                  .high = 1372};
        out[kThermocouples + k] = {.name = kOpenNames[k].view(),
                                   .unit = "",
                                   .read = [](Tc8& t, size_t which) { return t.inputs->open[which] ? 1.0 : 0.0; },
                                   .which = k,
                                   .write =
                                       [](Tc8& t, size_t which, double value) {
                                           t.inputs->open[which] = value != 0;
                                           return std::string{};
                                       },
                                   .low = 0,
                                   .high = 1};
        out[2 * kThermocouples + k] = {.name = kVoltNames[k].view(),
                                       .unit = "V",
                                       .read = [](Tc8& t, size_t which) { return t.inputs->pin_volts(which); },
                                       .which = k};
    }
    return out;
}();

inline constexpr auto kSignals = common::joined(kThermocoupleSignals, std::to_array<Signal>({
    {.name = "supply",
     .unit = "V",
     .read = [](Tc8& t, size_t) { return t.inputs->supply; },
     .write =
         [](Tc8& t, size_t, double value) {
             t.inputs->supply = value;
             return std::string{};
         },
     .low = 0,
     .high = 32},
    {.name = "board.c",
     .unit = "C",
     .read = [](Tc8& t, size_t) { return t.inputs->board_celsius; },
     .write =
         [](Tc8& t, size_t, double value) {
             t.inputs->board_celsius = value;
             return std::string{};
         },
     .low = -40,
     .high = 150},
    {.name = "can.bit_rate", .unit = "bit/s", .read = [](Tc8& t, size_t) { return double(t.soc.can->bit_rate()); }},
    {.name = "can.sent", .unit = "", .read = [](Tc8& t, size_t) { return double(t.soc.can->frames_sent()); }},
    {.name = "can.received", .unit = "", .read = [](Tc8& t, size_t) { return double(t.soc.can->frames_received()); }},
    {.name = "can.missed", .unit = "", .read = [](Tc8& t, size_t) { return double(t.soc.can->frames_missed()); }},
    {.name = "flash.erased", .unit = "", .read = [](Tc8& t, size_t) { return double(t.soc.flash->sectors_erased()); }},
}));
static_assert(common::signals_are_sound(kSignals));

}  // namespace sim::racegrade_tc8
