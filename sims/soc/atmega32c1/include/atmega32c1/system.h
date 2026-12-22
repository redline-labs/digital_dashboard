// The reset causes, the watchdog, the place of the interrupt vectors, sleep, and the registers of modules that are not
// modelled: those are storage, and the first access of each is logged as a model gap.
#pragma once

#include <functional>

#include "avr/machine.h"

namespace sim::atmega32c1 {

// What the fuses say (data sheet, "Fuse Bits"). A board's, and never changed at run time.
struct Fuses {
    uint16_t boot_start;     // words: the boot section BOOTSZ gives
    bool reset_to_boot;      // BOOTRST programmed
};

class System final : public avr::Device {
   public:
    explicit System(Fuses fuses);

    enum class Cause : uint8_t { PowerOn = 0x01, External = 0x02, BrownOut = 0x04, Watchdog = 0x08 };
    // The next reset is for this reason. (A watchdog reset says so itself.)
    void set_cause(Cause cause) {
        cause_ = cause;
    }
    // MCUCR was written: the pull-ups may have been switched off or on.
    std::function<void()> on_pull_ups;
    uint64_t watchdog_resets() const {
        return watchdog_resets_;
    }

    uint64_t next_event() const override {
        return check_;
    }
    void sync(uint64_t now) override;
    void reset() override;
    void write(uint16_t address, uint8_t value) override;
    void acknowledge(unsigned vector) override;
    void attach(avr::Machine& machine) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    uint64_t timeout() const;
    void write_watchdog(uint8_t value);
    void write_control(uint8_t value);
    void plan();

    const Fuses fuses_;
    Cause cause_ = Cause::PowerOn;
    // WDR only notes the time (CpuState::wdr_at), so the watchdog looks at it when it would have bitten, and looks
    // again later if it was fed since
    uint64_t check_ = kNever;
    uint64_t watchdog_window_ = 0;  // WDE and the prescaler may change until then
    uint64_t vector_window_ = 0;    // IVSEL may
    uint64_t watchdog_resets_ = 0;
};

}  // namespace sim::atmega32c1
