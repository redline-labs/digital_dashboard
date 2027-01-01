// The timer modules, after the MPC565's MIOS14 (chapter 17 of its manual): two counters behind one prescaler, captures
// of outside edges, compares, and the flags of all of them. The chip has two, which differ in the interrupt sources.
//
//   submodule 0       the 24-bit counter (MMCSM0), in a word
//   4:16 and 8:18     two pairs of captures of it, which a tone wheel's sensor drives
//   32, 34            compares with it, which match at every pass of the count, whatever their mode
//   44                the 16-bit counter (MMCSM44)
//   46                a compare with that (sc560002/pwm_compare.h)
//
// The other units' registers are storage. Widths, the prescaler's divide, when the counters run and what a compare does
// were measured (November 2026).
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/irq_line.h"
#include "mcore/device.h"
#include "sc560002/edge_train.h"
#include "sc560002/intc.h"
#include "sc560002/mios_counter.h"
#include "sc560002/pwm_compare.h"

namespace sim::sc560002 {

// By the addresses, 0xD80000 and 0xF80000.
enum class MiosUnit : uint8_t { D8, F8 };

// The interrupt source that a submodule's flag raises. Measured for 32, 34 and 44 of both units, and for 46 and 47 of
// F8; the others follow from their order.
struct MiosSource {
    int flag;
    int d8;
    int f8;

    constexpr int of(MiosUnit unit) const {
        return unit == MiosUnit::D8 ? d8 : f8;
    }
};
inline constexpr std::array<MiosSource, 11> kMiosSources{{
    {.flag = 16, .d8 = 40, .f8 = 25},
    {.flag = 18, .d8 = 41, .f8 = 26},
    {.flag = 20, .d8 = 42, .f8 = 27},
    {.flag = 24, .d8 = 43, .f8 = 28},
    {.flag = 32, .d8 = 44, .f8 = 29},
    {.flag = 34, .d8 = 45, .f8 = 30},
    {.flag = 36, .d8 = 46, .f8 = 31},
    {.flag = 38, .d8 = 47, .f8 = 32},
    {.flag = 44, .d8 = 48, .f8 = 33},
    {.flag = 46, .d8 = 49, .f8 = 34},
    {.flag = 47, .d8 = 50, .f8 = 35},
}};
static_assert(
    [] {
        uint64_t seen = 0;
        for (const MiosSource& row : kMiosSources) {
            for (const int source : {row.d8, row.f8}) {
                if (source < 0 || source >= Intc::kSources || ((seen >> source) & 1) != 0) {
                    return false;
                }
                seen |= uint64_t{1} << source;
            }
        }
        return true;
    }(),
    "a source that the controller does not have, or one with two flags");

class Mios final : public mcore::Device {
   public:
    static constexpr std::array<mcore::DeviceRegister, 25> kRegisters{{
        {"MMCSM0_CNT", 0x000, 4},         {"MMCSM0_SCR_HI", 0x00E, 1},
        {"MMCSM0_SCR_LO", 0x00F, 1},      {"MDASM4_DATA", 0x020, 4},
        {"MDASM4_SCR", 0x02E, 2},         {"MDASM8_DATA", 0x040, 4},
        {"MDASM8_SCR", 0x04E, 2},         {"MDASM16_DATA", 0x080, 4},
        {"MDASM16_SCR", 0x08E, 2},        {"MDASM18_DATA", 0x090, 4},
        {"MDASM18_SCR", 0x09E, 2},        {"MDASM32_DATA", 0x100, 4},
        {"MDASM34_DATA", 0x110, 4},       {"MMCSM44_CNT", 0x160, 2},
        {"MMCSM44_ML", 0x162, 2},         {"MMCSM44_SCR_HI", 0x166, 1},
        {"MMCSM44_SCR_LO", 0x167, 1},     {"MDASM46_AR", 0x170, 2},
        {"MDASM46_SCR", 0x176, 2},        {"MCR", 0x206, 2},
        {"MCPSM_SCR_HI", 0x216, 1},       {"MCPSM_SCR_LO", 0x217, 1},
        {"MIRSM_SR", 0x300, 2, 3, 0x40},  {"MIRSM_ER", 0x304, 2, 3, 0x40},
        {"MIRSM_RPR", 0x306, 2, 3, 0x40},
    }};
    static constexpr size_t kCapturePairs = 2;

    Mios(std::string name, MiosUnit unit);
    static mcore::Placement placement(uint32_t base) {
        return {.base = base, .size = 0x1'0000};
    }

    void connect_irq(common::IrqSink& sink);
    // The line to one of the controller's sources. Null: this unit does not have it.
    common::IrqLine* irq_line(int source);

    // ---- what comes from outside: the edges on a capture pair's input
    // With `period` ticks between them from `at` on, 0 for none (EdgeTrain::set_period). `at` may be before the time
    // that the program has brought the unit to: an edge that falls between the two is taken at once, with its own
    // time's count.
    void set_edge_period(int pair, uint64_t period, uint64_t at);
    void set_edge_pattern(int pair, std::vector<uint32_t> pattern) {
        pairs_[size_t(pair)].train.set_pattern(std::move(pattern));
    }
    uint64_t edge_period(int pair) const {
        return pairs_[size_t(pair)].train.period();
    }
    // All of them, captured or not.
    uint64_t edge_count(int pair) const {
        return pairs_[size_t(pair)].train.edges();
    }

    // ---- what it does
    bool pwm_pin() const {
        return pwm_.pin();
    }
    // The 24-bit counter, also at a time before its last change; and the 16-bit one.
    uint32_t count(uint64_t t) const {
        return t < counter_changed_at_ ? counter_before_.at(t) : counter_.at(t);
    }
    uint16_t mm_count(uint64_t t) const {
        return uint16_t(modulus_.at(t));
    }
    bool counter_runs() const {
        return counter_.running();
    }
    bool modulus_runs() const {
        return modulus_.running();
    }

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    std::span<const mcore::DeviceRegister> registers() const override {
        return kRegisters;
    }
    uint64_t next_event() const override {
        return next_event_;
    }
    void sync(uint64_t now) override;
    void core_clock_changed(uint64_t now) override;
    // The control registers are cleared and the counters stop. They keep their counts, latches and prescalers.
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    // A pair of captures with one input.
    struct CapturePair {
        EdgeTrain train;
        bool edge_latched = false;  // one has been since the mode was set, by the unit on its own
    };
    struct Flags {
        uint16_t status = 0;
        uint16_t enable = 0;
    };

    uint16_t halfword(uint32_t offset) const;
    void write_halfword(uint32_t offset, uint16_t lanes, uint16_t value);
    void write_flags(uint32_t offset, uint16_t lanes, uint16_t value);
    void restart_count(ModulusCounter& counter, uint32_t scr);
    void write_prescaler(uint16_t lanes);
    void reset_submodules();

    uint64_t clock_ticks() const;
    uint32_t clocks_per_count(uint32_t scr) const;
    bool frozen(bool freeze_enable) const;
    bool clock_runs(uint32_t scr) const;
    void gate_counters();
    void keep_counter();

    void plan();
    void plan_next_event();
    uint64_t next_match24(size_t unit, uint64_t after) const;
    void take_events_at(uint64_t t);
    void capture(size_t pair, uint64_t t);
    void capture_alone(size_t pair, uint64_t t);
    void set_flag(int flag);
    void update_lines();

    void report_counter_scr(uint32_t scr) const;
    void report_pwm_control() const;
    void report_unit_without_input(uint32_t scr) const;

    // The control registers, and storage for what has no model. What a part below holds is not kept here.
    mcore::RegisterBytes registers_;
    std::array<Flags, 3> flags_;
    ModulusCounter counter_{0xFF'FFFF};
    // As it was before the last time it was changed at, for an edge that is dated before that.
    ModulusCounter counter_before_{0xFF'FFFF};
    uint64_t counter_changed_at_ = 0;
    ModulusCounter modulus_{0xFFFF};
    PwmCompare pwm_;
    std::array<CapturePair, kCapturePairs> pairs_;
    std::array<common::IrqLine, kMiosSources.size()> lines_;  // as kMiosSources has them
    const MiosUnit unit_;

    uint64_t now_ = 0;
    // When each part does something next.
    uint64_t counter_overflow_ = kNever;
    uint64_t modulus_overflow_ = kNever;
    std::array<uint64_t, 2> match24_{kNever, kNever};
    uint64_t pwm_match_ = kNever;
    uint64_t next_event_ = kNever;
};

}  // namespace sim::sc560002
