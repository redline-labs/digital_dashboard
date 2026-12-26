// What differs between the parts that carry a FlexCAN2, described by the SoC.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "flexcan/registers.h"

namespace sim::peripherals::flexcan {

inline constexpr size_t kMaxBuffers = 64;

// Consecutive buffers whose flags raise one interrupt line.
struct BufferGroup {
    uint8_t first;
    uint8_t count;
};

struct Variant {
    size_t buffers;
    uint32_t mcr_out_of_reset;
    uint32_t mcr_bits;       // the bits of MCR's high half it has: a write leaves the others 0
    uint32_t mcr_fixed = 0;  // and those that always read 1
    std::span<const BufferGroup> groups;

    constexpr bool has_individual_masks() const {
        return (mcr_bits & Mcr::kIndividualMasking) != 0;
    }
};

// A buffer no group has would never interrupt, and one in two groups would interrupt twice; both are silent.
constexpr bool is_sound(const Variant& v) {
    size_t next = 0;
    for (const BufferGroup& g : v.groups) {
        if (g.count == 0 || g.first != next) {
            return false;
        }
        next += g.count;
    }
    const Mcr mcr(v.mcr_out_of_reset);
    return next == v.buffers && v.buffers >= 16 && v.buffers <= kMaxBuffers &&  // (buffers 14 and 15 have masks)
           (v.mcr_bits & Mcr::kBase) == Mcr::kBase && (v.mcr_bits & v.mcr_fixed) == 0 &&
           (mcr.bits() & ~(v.mcr_bits | v.mcr_fixed)) == 0 && (mcr.bits() & v.mcr_fixed) == v.mcr_fixed &&
           mcr.stopped() && mcr.with_status(mcr.freeze_requested(), mcr.disable_requested()).bits() == mcr.bits();
}

// The clocks, in Hz: the machine's tick, and CR's two sources.
struct Clocks {
    uint64_t tick_hz;
    uint64_t system_hz;
    uint64_t oscillator_hz;

    constexpr uint64_t source_hz(Control control) const {
        return control.has(Control::kSystemClock) ? system_hz : oscillator_hz;
    }
    // ticks per bit at the control register's timing
    constexpr uint64_t bit_ticks(Control control) const {
        const uint64_t clocks = uint64_t{control.prescaler()} * control.quanta();
        const uint64_t source = source_hz(control);
        const uint64_t ticks = (tick_hz * clocks + source / 2) / source;
        return ticks > 0 ? ticks : 1;
    }
};

}  // namespace sim::peripherals::flexcan
