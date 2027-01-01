// An access to part of a register. Registers are big-endian: byte 0 is the most significant one, and an access of
// `size` bytes at byte `byte` of a register of `width` bytes touches one lane of it.
//
// An access that runs past the register's end is taken as the register's bytes followed by others that read 0 and that
// a write drops, and is noted (BadAccessKind::WiderThanRegister).
#pragma once

#include <algorithm>
#include <cstdint>

#include "mcore/bad_access.h"

namespace sim::sc560002 {

constexpr uint32_t lane_mask(unsigned size) {
    return uint32_t((uint64_t{1} << (8 * size)) - 1);
}

// The bytes of an access that lie in the register.
constexpr unsigned lane_inside(unsigned width, uint32_t byte, unsigned size) {
    const unsigned inside = byte >= width ? 0 : std::min(size, width - byte);
    if (inside < size) {
        mcore::bus_note::raise(mcore::BadAccessKind::WiderThanRegister);
    }
    return inside;
}

constexpr uint32_t lane_read(uint32_t reg, unsigned width, uint32_t byte, unsigned size) {
    const unsigned inside = lane_inside(width, byte, size);
    if (inside == 0) {
        return 0;
    }
    return ((reg >> (8 * (width - byte - inside))) & lane_mask(inside)) << (8 * (size - inside));
}

// `reg` after the write of `value`.
constexpr uint32_t lane_write(uint32_t reg, unsigned width, uint32_t byte, unsigned size, uint32_t value) {
    const unsigned inside = lane_inside(width, byte, size);
    if (inside == 0) {
        return reg;
    }
    const unsigned shift = 8 * (width - byte - inside);
    const uint32_t written = (value >> (8 * (size - inside))) & lane_mask(inside);
    return (reg & ~(lane_mask(inside) << shift)) | (written << shift);
}

// The bits that a write of `value` has ones for, in the lane that it touches.
constexpr uint32_t lane_ones(unsigned width, uint32_t byte, unsigned size, uint32_t value) {
    return lane_write(0, width, byte, size, value);
}

// `reg` after the write of `value`, where a 1 clears its bit.
constexpr uint32_t lane_clear(uint32_t reg, unsigned width, uint32_t byte, unsigned size, uint32_t value) {
    return reg & ~lane_ones(width, byte, size, value);
}

// Whether an access of `size` bytes at `offset` touches the register of `width` bytes at `reg`.
constexpr bool overlaps(uint32_t offset, unsigned size, uint32_t reg, unsigned width) {
    return offset < reg + width && offset + size > reg;
}

// Whether `offset` lies in that register.
constexpr bool within(uint32_t offset, uint32_t reg, unsigned width) {
    return offset >= reg && offset < reg + width;
}

}  // namespace sim::sc560002
