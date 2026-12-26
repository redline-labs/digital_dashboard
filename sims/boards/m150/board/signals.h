// Everything on the M150 that has a name: what its CAN controllers counted (can1..can3: FlexCAN A..C), and its core.
#pragma once

#include <array>
#include <cstddef>

#include "common/signal.h"
#include "m150/board/m150.h"

namespace sim::m150 {

using Signal = common::Signal<Board>;

inline constexpr size_t kCanPortCount = 3;
inline constexpr auto kBitRateNames = common::indexed_names<kCanPortCount>("can", ".bit_rate");
inline constexpr auto kSentNames = common::indexed_names<kCanPortCount>("can", ".sent");
inline constexpr auto kReceivedNames = common::indexed_names<kCanPortCount>("can", ".received");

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
    // taken since power-on
    {"interrupts", "", [](Board& b, size_t) { return double(b.m.stats().interrupts); }},
    // 1 while the core sleeps
    {"waiting", "", [](Board& b, size_t) { return b.m.waiting() ? 1.0 : 0.0; }},
}));
static_assert(common::signals_are_sound(kSignals));

}  // namespace sim::m150
