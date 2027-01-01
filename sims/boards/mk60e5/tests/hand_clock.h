// A clock that a test sets, for a chip without a machine.
#pragma once

#include <cstdint>

#include "common/clock.h"

namespace sim::mk60e5::test {

struct HandClock {
    uint64_t hz = 240'000'000;
    uint64_t now = 0;

    common::Clock clock() {
        return {[this] { return now; }, &hz};
    }
    uint64_t ticks(double ms) const {
        return uint64_t(ms * double(hz) / 1000);
    }
    void at_ms(double ms) {
        now = ticks(ms);
    }
    void wait_ms(double ms) {
        now += ticks(ms);
    }
};

}  // namespace sim::mk60e5::test
