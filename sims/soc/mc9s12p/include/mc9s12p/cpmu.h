// The clock, reset and power management unit (S12CPMU, $0034-$003F and $02F0-$02FF): the PLL from the 1 MHz internal
// reference, its lock time and the bus clock that follows, the real-time interrupt, the watchdog and the reset flags.
//
// The internal reference is exactly 1 MHz whatever its trim. No crystal is connected (UPOSC stays 0). The low-voltage
// and temperature monitors and the autonomous periodical interrupt are storage.
#pragma once

#include <array>
#include <cstdint>

#include "common/irq_line.h"
#include "hcs12/machine.h"
#include "hcs12/periph.h"

namespace sim::mc9s12p {

inline constexpr uint64_t kTickHz = 64'000'000;
inline constexpr uint64_t kReferenceHz = 1'000'000;

class FlashController;

class Cpmu final : public hcs12::Periph {
   public:
    // $0034 is offset 0, $02F0 offset $10
    static constexpr uint16_t kHigh = 0x10;

    explicit Cpmu(const FlashController& flash) : hcs12::Periph("cpmu", common::Timing::Timed), flash_(flash) {
    }

    common::IrqLine rti_irq;
    common::IrqLine lock_irq;

    bool locked() const {
        return locked_;
    }
    bool watchdog_running() const {
        return cop_deadline_ != kNever;
    }

    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void reset() override;
    uint8_t read(uint16_t offset) override;
    void write(uint16_t offset, uint8_t value) override;
    std::span<const hcs12::DeviceRegister> registers() const override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    void apply_clock();
    void relock(uint64_t now);
    uint64_t rti_period() const;  // ticks, 0 when off
    uint64_t cop_period() const;  // likewise
    void restart_cop(uint64_t now);
    void arm_cop(uint64_t now, uint8_t value);
    void watchdog_reset();
    void update_irqs(uint64_t now);

    const FlashController& flash_;
    std::array<uint8_t, 0x20> regs_{};
    uint8_t reset_flags_ = 0;  // PORF, LVRF, ILAF: a reset leaves them
    bool locked_ = false;
    bool unprotected_ = false;
    bool cop_written_ = false;
    bool cop_armed_ = false;  // $55 was written
    uint64_t lock_at_ = kNever;
    uint64_t rti_at_ = kNever;
    uint64_t cop_start_ = 0;
    uint64_t cop_deadline_ = kNever;
};

}  // namespace sim::mc9s12p
