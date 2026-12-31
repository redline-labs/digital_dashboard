// The CPU12's programmer-visible state and the result of a run of the core.
#pragma once

#include <cstdint>

#include "common/common.h"
#include "common/run.h"

namespace sim::hcs12 {

// Condition code register bits (CCR = S X H I N Z V C).
namespace ccr {
inline constexpr uint8_t kC = 0x01;
inline constexpr uint8_t kV = 0x02;
inline constexpr uint8_t kZ = 0x04;
inline constexpr uint8_t kN = 0x08;
inline constexpr uint8_t kI = 0x10;
inline constexpr uint8_t kH = 0x20;
inline constexpr uint8_t kX = 0x40;
inline constexpr uint8_t kS = 0x80;
inline constexpr uint8_t kReset = kS | kX | kI;
}  // namespace ccr

struct CpuState {
    uint16_t d = 0;  // A:B
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t sp = 0;
    uint16_t pc = 0;
    uint8_t ccr = ccr::kReset;

    // Clearing I holds interrupts off for one more instruction.
    bool irq_inhibit = false;
    // WAI or STOP has stacked the registers already: the interrupt that ends it only fetches its vector.
    bool stacked = false;

    // Bus cycles executed since reset: the core's only clock. The machine converts them to ticks.
    uint64_t cycles = 0;

    // A breakpoint at this pc is passed once (the resume of a stop at a breakpoint).
    int32_t skip_watch_pc = -1;

    constexpr uint8_t a() const {
        return uint8_t(d >> 8);
    }
    constexpr uint8_t b() const {
        return uint8_t(d);
    }
    constexpr void set_a(uint8_t value) {
        d = uint16_t((value << 8) | (d & 0xFF));
    }
    constexpr void set_b(uint8_t value) {
        d = uint16_t((d & 0xFF00) | value);
    }
    constexpr bool flag(uint8_t mask) const {
        return (ccr & mask) != 0;
    }
    constexpr void set_flag(uint8_t mask, bool on) {
        ccr = uint8_t(on ? (ccr | mask) : (ccr & ~mask));
    }
    constexpr bool operator==(const CpuState&) const = default;
};

using common::Stop;
using common::StopKind;

}  // namespace sim::hcs12
