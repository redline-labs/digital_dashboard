// Simulated time between a machine's ticks and seconds.
#pragma once

#include <cstdint>
#include <limits>

namespace sim::common {

// `ticks` after `now`, or the last tick if that is past it.
constexpr uint64_t later(uint64_t now, uint64_t ticks) {
    const uint64_t left = std::numeric_limits<uint64_t>::max() - now;
    return now + (ticks < left ? ticks : left);
}

constexpr double to_seconds(uint64_t ticks, uint64_t hz) {
    return double(ticks) / double(hz);
}

// The nearest tick. A time before the start is tick 0 and one past the last tick is the last: agents and scenarios
// send any number, and a double outside a uint64_t's range has no defined conversion.
constexpr uint64_t to_ticks(double seconds, uint64_t hz) {
    const double ticks = seconds * double(hz) + 0.5;
    if (!(ticks > 0)) {
        return 0;
    }
    constexpr double kEnd = 18446744073709551616.0;  // 2^64
    return ticks >= kEnd ? std::numeric_limits<uint64_t>::max() : uint64_t(ticks);
}

}  // namespace sim::common
