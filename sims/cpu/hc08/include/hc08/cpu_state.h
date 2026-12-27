// The CPU08's programmer-visible state and the result of a run of the core.
#pragma once

#include <cstdint>

#include "common/common.h"
#include "common/run.h"

namespace sim::hc08 {

// Condition code register bits (CCR = V 1 1 H I N Z C).
namespace ccr {
inline constexpr uint8_t kC = 0x01;
inline constexpr uint8_t kZ = 0x02;
inline constexpr uint8_t kN = 0x04;
inline constexpr uint8_t kI = 0x08;
inline constexpr uint8_t kH = 0x10;
inline constexpr uint8_t kV = 0x80;
inline constexpr uint8_t kOnes = 0x60;  // bits 6 and 5 always read 1
}  // namespace ccr

struct CpuState {
    uint8_t a = 0;
    uint16_t hx = 0;  // H:X, the 16-bit index register
    uint16_t sp = 0x00FF;
    uint16_t pc = 0;
    uint8_t ccr = ccr::kOnes | ccr::kI;

    // Bus cycles executed since reset: the core's only clock. The machine converts them to ticks.
    uint64_t cycles = 0;

    // CLI (and TAP clearing I) holds interrupts off for one more instruction.
    bool irq_inhibit = false;

    // A breakpoint at this pc is passed once (the resume of a stop at a breakpoint).
    int32_t skip_watch_pc = -1;

    constexpr uint8_t h() const {
        return uint8_t(hx >> 8);
    }

    constexpr uint8_t x() const {
        return uint8_t(hx);
    }

    constexpr void set_h(uint8_t value) {
        hx = uint16_t((uint16_t(value) << 8) | (hx & 0xFF));
    }

    constexpr void set_x(uint8_t value) {
        hx = uint16_t((hx & 0xFF00) | value);
    }

    constexpr bool flag(uint8_t mask) const {
        return (ccr & mask) != 0;
    }

    constexpr void set_flag(uint8_t mask, bool on) {
        ccr = uint8_t(on ? (ccr | mask) : (ccr & ~mask));
    }
};

using common::Stop;
using common::StopKind;

}  // namespace sim::hc08
