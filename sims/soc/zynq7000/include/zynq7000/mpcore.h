// The Cortex-A9 MPCore's private memory region (Cortex-A9 MPCore TRM r4p1, DDI 0407I): the SCU, the interrupt
// controller (GIC v1: the distributor and one CPU interface per core), the global timer, and each core's private
// timer and watchdog. One device over the region's 8 KB, because its first page holds four of them.
//
// Registers banked per core are chosen by the accessing core (BusHost::requester()). The timers count PERIPHCLK,
// which is the core clock divided by two on the Zynq (CPU_6x4x, at the 6:2:1 ratio the parts ship with).
//
// The GIC is modelled as one security state: every interrupt is Secure (group 0) and signals IRQ, which is how a
// firmware that never programs ICDISR sees it. Priorities keep their top five bits, as the A9's do. An interrupt is
// not signalled again while it is active, and a CPU interface signals only what is above both its priority mask and
// its running priority. Level-sensitive shared interrupts stay pending while their line is high, so acknowledging
// one whose source is still asserted leaves it active and pending.
//
// The watchdog runs in timer mode; in watchdog mode it counts the same and sets its reset flag at zero, but the
// reset itself is a model gap (logged): a firmware that relies on one stops making progress visibly instead.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "armv7/machine.h"
#include "common/irq_line.h"
#include "common/mmio.h"
#include "zynq7000/map.h"

namespace sim::zynq7000 {

class MpCore final : public common::MmioDevice, public common::IrqSink {
   public:
    static constexpr unsigned kMaxCores = 2;
    static constexpr unsigned kInterrupts = irq::kCount;
    static constexpr uint64_t kPeriphDivider = 2;  // PERIPHCLK = core clock / 2

    explicit MpCore(armv7::Machine& m);

    // A shared interrupt's line (32..95), for the peripherals.
    common::IrqLine line(unsigned id) {
        return common::IrqLine(this, static_cast<int>(id));
    }
    void set_line(int id, bool on) override;

    uint32_t read(uint32_t offset, unsigned size) override;
    uint32_t peek(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    const common::FreeRunningCounter* free_running() const override {
        return &global_timer_;
    }
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

    // What a core's IRQ input is (for tests and the debugger).
    bool irq_signalled(unsigned core) const {
        return signalled_[core];
    }

   private:
    struct Timer {  // a private timer, or the watchdog in either mode
        uint32_t load = 0;
        uint32_t control = 0;
        uint32_t status = 0;
        uint32_t counter = 0;  // at `base`
        uint64_t base = 0;     // core tick the counter was last set at
        bool armed = false;    // counting towards a zero not yet signalled
        std::array<uint8_t, 7> unused{};  // (common/snapshot_io.h)
        bool enabled() const {
            return (control & 1) != 0;
        }
        uint64_t divider() const {
            return kPeriphDivider * (((control >> 8) & 0xFF) + 1);
        }
        uint32_t value(uint64_t now) const;
        uint64_t zero_at() const;  // the next tick the counter reaches 0 (kNever when stopped)
        void set(uint64_t now, uint32_t v) {
            counter = v;
            base = now;
            armed = true;
        }
    };
    struct PerCore {
        // GIC: banked SGI/PPI state
        std::array<uint8_t, 16> sgi_sources{};  // pending, by source core
        std::array<uint8_t, 16> sgi_active_source{};
        uint16_t sgi_active = 0;
        uint16_t ppi_enabled = 0;   // bits for IDs 16..31
        uint16_t ppi_pending = 0;
        uint16_t ppi_active = 0;
        std::array<uint8_t, 32> priority{};
        // CPU interface
        uint32_t ctlr = 0, pmr = 0, bpr = 2;
        // acknowledged, not yet ended: IDs with the SGI source in bits 12:10, oldest first (nesting is bounded by
        // the 32 priority levels)
        std::array<uint32_t, 32> active{};
        uint32_t active_count = 0;
        // global timer, banked parts
        uint32_t gt_control = 0;  // bits 3:1
        uint32_t gt_status = 0;
        uint64_t gt_compare = 0;
        uint32_t gt_increment = 0;
        bool gt_armed = false;
        std::array<uint8_t, 3> unused{};  // (common/snapshot_io.h)
        Timer timer, watchdog;
        uint32_t watchdog_reset = 0;
        uint32_t watchdog_disable_step = 0;
    };

    uint32_t read_word(uint32_t offset, bool side_effects);
    void write_word(uint32_t offset, uint32_t value);
    uint32_t scu_read(uint32_t offset) const;
    void scu_write(uint32_t offset, uint32_t value);
    uint32_t cpu_interface_read(unsigned core, uint32_t offset, bool side_effects);
    void cpu_interface_write(unsigned core, uint32_t offset, uint32_t value);
    uint32_t distributor_read(unsigned core, uint32_t offset) const;
    void distributor_write(unsigned core, uint32_t offset, uint32_t value);
    uint32_t timer_read(unsigned core, uint32_t offset);
    void timer_write(unsigned core, uint32_t offset, uint32_t value);
    uint32_t global_timer_read(unsigned core, uint32_t offset);
    void global_timer_write(unsigned core, uint32_t offset, uint32_t value);

    // GIC state
    bool pending(unsigned core, unsigned id) const;
    bool active(unsigned core, unsigned id) const;
    bool enabled(unsigned core, unsigned id) const;
    uint8_t priority(unsigned core, unsigned id) const;
    bool edge(unsigned id) const;
    void raise_ppi(unsigned core, unsigned id);
    // The highest-priority pending interrupt for `core`, or 1023 when there is none.
    unsigned highest_pending(unsigned core) const;
    uint32_t running_priority(unsigned core) const;
    void update();

    // timers
    uint64_t global_counter(uint64_t now) const;
    uint64_t global_compare_at(const PerCore& c) const;
    void run_timers(uint64_t now);
    uint64_t earliest_timer() const;
    void timers_changed();

    armv7::Machine& m_;
    unsigned cores_;
    std::array<PerCore, kMaxCores> core_;
    std::array<bool, kMaxCores> signalled_{};

    // SCU
    uint32_t scu_control_ = 0, scu_power_ = 0, scu_filter_start_ = 0, scu_filter_end_ = 0, scu_sac_ = 0,
             scu_snsac_ = 0;
    // distributor, shared interrupts (32..95); index by ID
    uint32_t dcr_ = 0;
    std::array<bool, kInterrupts> enabled_{}, latched_{}, line_{}, active_{};
    std::array<uint8_t, kInterrupts> priority_{}, targets_{};
    std::array<uint32_t, kInterrupts / 16> config_{};
    std::array<uint32_t, kInterrupts / 32> security_{};
    // global timer, shared parts
    bool gt_enabled_ = false;
    uint32_t gt_prescaler_ = 0;
    uint64_t gt_counter_ = 0;  // at gt_base_
    uint64_t gt_base_ = 0;
    // earliest_timer(), kept: it is asked for at every access, and only a timer's register or expiry changes it
    uint64_t next_event_ = kNever;
    common::FreeRunningCounter global_timer_;
};

}  // namespace sim::zynq7000
