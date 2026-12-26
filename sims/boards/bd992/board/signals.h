// The BD992's names that are the board's: what its CAN controllers counted (can0, can1: the PS's), and whether the
// programmable logic has its bitstream. The debugger's target adds what depends on the selected core.
#pragma once

#include <array>
#include <cstddef>

#include "bd992/board/bd992.h"
#include "common/signal.h"

namespace sim::bd992 {

using Signal = common::Signal<Board>;

inline constexpr size_t kCanPortCount = 2;
inline constexpr auto kBitRateNames = common::indexed_names<kCanPortCount>("can", ".bit_rate", 0);
inline constexpr auto kSentNames = common::indexed_names<kCanPortCount>("can", ".sent", 0);
inline constexpr auto kReceivedNames = common::indexed_names<kCanPortCount>("can", ".received", 0);

inline constexpr auto kCanSignals = [] {
    std::array<Signal, 3 * kCanPortCount> out{};
    for (size_t k = 0; k < kCanPortCount; k++) {
        out[3 * k] = {.name = kBitRateNames[k].view(),
                      .unit = "bit/s",
                      .read = [](Board& b, size_t port) { return double(b.soc.can[port]->bit_rate()); },
                      .which = k};
        out[3 * k + 1] = {.name = kSentNames[k].view(),
                          .unit = "",
                          .read = [](Board& b, size_t port) { return double(b.soc.can[port]->frames_sent()); },
                          .which = k};
        out[3 * k + 2] = {.name = kReceivedNames[k].view(),
                          .unit = "",
                          .read = [](Board& b, size_t port) { return double(b.soc.can[port]->frames_received()); },
                          .which = k};
    }
    return out;
}();
inline constexpr auto kSignals = common::joined(kCanSignals, std::to_array<Signal>({
    {"pl_configured", "", [](Board& b, size_t) { return b.soc.devcfg->pl_configured() ? 1.0 : 0.0; }},
}));
static_assert(common::signals_are_sound(kSignals));

}  // namespace sim::bd992
