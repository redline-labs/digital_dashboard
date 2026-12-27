// Reading and writing the values an instruction holds or moves.
#pragma once

#include <cstdint>

namespace sim::hc08 {

// The CPU08 is big-endian: a 16-bit value in memory is its high byte, then its low byte.
[[gnu::always_inline]] inline uint16_t load_be16(const uint8_t* p) {
    return uint16_t((uint16_t(p[0]) << 8) | p[1]);
}

[[gnu::always_inline]] inline void store_be16(uint8_t* p, uint16_t value) {
    p[0] = uint8_t(value >> 8);
    p[1] = uint8_t(value);
}

// Sign-extend a byte (branch offsets, AIS/AIX operands).
[[gnu::always_inline]] constexpr int16_t sext8(uint8_t value) {
    return int16_t(int8_t(value));
}

}  // namespace sim::hc08
