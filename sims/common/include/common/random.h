// A splitmix64 stream keyed by its seed: the same numbers on every host and with every compiler, for noise and chance
// that a run has to repeat.
#pragma once

#include <cstdint>

namespace sim::common {

class Random {
   public:
    explicit constexpr Random(uint64_t seed) : state_(mix(seed ^ 0x6a09e667f3bcc909ull)) {
    }

    constexpr uint64_t next() {
        state_ += 0x9e3779b97f4a7c15ull;
        return mix(state_);
    }
    // in [0, 1)
    constexpr double uniform() {
        return double(next() >> 11) / 9007199254740992.0;
    }

   private:
    static constexpr uint64_t mix(uint64_t z) {
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    uint64_t state_;
};

}  // namespace sim::common
