// The ASIC's sense of the valve drivers: a mux selects a driver output, and a converter compares its node with a
// reference. Measured (November 2026); docs/sims/mk60e5-asic.md has the readings behind it.
//
// The mux (register 0x038, written) selects with its bit 3 the output of latch bit 2:0, so the outlets, bits 8 to 11,
// cannot be selected. What a node shows, in counts:
//   no output driven    a rest level near 0, and a reference of 1009
//   a regulated valve   its current: 51 counts per 100 mA
//   an HSV              its current over the time since it was latched: it rises with the full rail until it first
//                       reaches the level (register 0x110 or 0x138, times 4), and settles there
//
// The converter runs free on a cycle of 143.82 us, its phase that of the power-on. A conversion is done when a cycle
// has ended since it began, and it begins with a write of the mux or a read of the reference (register 0x030). Reading
// the reference hands the node over to the next read of the node, once.
//
// On a latched HSV's own selection no cycle ends from the start of its rise until it reaches its level: the gap. A
// conversion that a write of the mux began still ends in it.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "common/clock.h"
#include "common/common.h"
#include "mk60e5/board/valves.h"

namespace sim::mk60e5 {

// The current read-back of a regulated valve, its setpoint's scale with two more bits. Under `detuned`
// (asic_reg::ConfigOverwrite::Detunes) it swings about the setpoint while the regulator holds that.
uint32_t regulated_counts(const Valves& valves, int valve, bool detuned, const common::Clock& clock);

class DriverSense {
   public:
    // What the converter sees.
    struct Inputs {
        const Valves& valves;
        const common::Clock& clock;
        uint64_t powered_at;
        double battery_volts;
        uint16_t mux;
        uint16_t detuned;                                      // bit n: valve n
        std::array<std::optional<uint8_t>, 2> suction_levels;  // the front and the rear HSV's, once written
    };

    // The mux was written, `in` with its new value.
    void mux_written(const Inputs& in, bool changed);

    // The reply to the frame after one that addressed the reference. `is_read`: it was no write's address.
    uint32_t reference(const Inputs& in, bool is_read);
    // ... after one that addressed the node.
    uint32_t node(const Inputs& in, bool is_read);

    void power_lost() {
        state_ = {};
    }
    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);

   private:
    struct Reading {
        uint32_t node;
        uint32_t reference;
    };
    struct SuctionCurve;
    struct Gap {
        uint64_t from;
        uint64_t until;  // kNever: the level is not reached
    };
    static Reading at_rest(const Inputs& in);
    static SuctionCurve suction_curve(const Inputs& in, size_t circuit);
    static std::optional<Gap> selected_gap(const Inputs& in);
    static bool cycle_ended(const Inputs& in, uint64_t from, uint64_t to);
    bool rewritten_lately(const Inputs& in) const;
    Reading suction_reading(const Inputs& in, size_t circuit, bool after_rewrite, bool* regulated = nullptr) const;
    Reading selected(const Inputs& in, bool after_rewrite) const;
    bool settled(const Inputs& in) const;
    bool from_before_the_gap(const Inputs& in) const;

    static constexpr int32_t kNone = -1;
    // (A snapshot takes the bytes: no padding.)
    struct State {
        uint64_t conversion_from = kNever;  // kNever: none since power-on
        uint64_t mux_written_at = kNever;
        uint64_t mux_selected_at = kNever;    // the write that last changed the selection
        int32_t handed_node = kNone;          // what the last read of the reference handed over
        int32_t handed_rewrite_node = kNone;  // ... as the data frame of a write of the mux reads it
        bool conversion_by_write = false;
        bool mux_rewritten = false;  // the last write repeated a selection
        std::array<uint8_t, 6> unused = {};
    };
    State state_;
};

}  // namespace sim::mk60e5
