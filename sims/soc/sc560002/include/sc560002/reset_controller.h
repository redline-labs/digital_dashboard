// The reset block at 0xFB0000 and all that resets the chip: software, the supply, the /RESET pin, the clock's loss.
//
//   +0  RCR  8 bits. SOFTRST, bit 7, resets the chip. FRCRSTOUT, bit 6, is stored; the RSTOUT pin is not modelled.
//   +1  RSR  8 bits, read only: the cause of the last reset alone, one of the bits below
//   +2, +3   read 0, whatever is written (measured)
//
// The bits are the MMC2107's. There is none for a low voltage: a supply that drops out comes back as a power-on, and a
// dip that does not is no reset at all (measured). The window repeats the block's 16 bytes, of which the last 12 are
// plain storage here.
//
// A power-on leaves the RAM undefined: a pseudo-random pattern here. Every other reset keeps the RAM, and the chips
// around. All of the chip's devices are reset each time.
#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "common/faults.h"
#include "common/net.h"
#include "mcore/device.h"
#include "sc560002/map.h"

namespace sim::sc560002 {

// Where a reset that the fault point makes comes from.
enum class ResetPulse : uint8_t { External, LossOfClock, LossOfLock, Watchdog, Software };
inline constexpr std::array kResetPulseEffects = {
    common::named("ext", ResetPulse::External), common::named("loc", ResetPulse::LossOfClock),
    common::named("lol", ResetPulse::LossOfLock), common::named("wdr", ResetPulse::Watchdog),
    common::named("soft", ResetPulse::Software)};

enum class ResetEvent : uint8_t { Reset, BootLoaderEntered };

class ResetController final : public mcore::Device {
   public:
    static constexpr std::array<mcore::DeviceRegister, 2> kRegisters{{
        {"RCR", 0, 1},
        {"RSR", 1, 1},
    }};

    // RSR
    static constexpr uint8_t kLol = 0x01;   // the clock synthesizer lost its lock
    static constexpr uint8_t kLoc = 0x02;   // or its reference
    static constexpr uint8_t kExt = 0x04;   // the /RESET pin
    static constexpr uint8_t kPor = 0x08;   // power-on
    static constexpr uint8_t kWdr = 0x10;   // a watchdog: none was found in the chip
    static constexpr uint8_t kSoft = 0x20;  // RCR.SOFTRST

    // How long a software reset takes by itself, for soft_reset_hold, measured to be 0.16 ms. The synthesizer's relock
    // comes on top (Pll::reset_relock_us). The half microsecond is chosen.
    static constexpr double kSoftResetSequenceUs = 160.5;

    static mcore::Placement placement() {
        return {.base = map::kReset, .size = map::kPage};
    }

    explicit ResetController(const common::FaultSite& site = {});

    // The vector table that the core starts from after a reset.
    uint32_t reset_vbr = 0;
    // How many ticks a software reset holds the chip for. It is asked before the reset.
    std::function<uint64_t()> soft_reset_hold;
    // `cause` is an RSR bit, and 0 for the boot loader.
    std::function<void(ResetEvent event, uint8_t cause)> on_event;

    // The supply: while it is low the core stands still and no reset is taken, and a rise is the power-on. The net
    // tells its listeners in order, so chips that have to see it first are connected before. `ram_salt` makes the RAM's
    // pattern another one each time.
    void connect_power_good(common::Net<bool>& good, std::function<uint32_t()> ram_salt);
    // The /RESET pin as an input. `due` is the tick at which a chip will pulse it, kNever if none will, and `taken` is
    // called when it has.
    void connect_external_reset(std::function<uint64_t()> due, std::function<void()> taken);
    // The /RESET pin as the chips around see it: up and down again at the end of every reset of this one.
    common::Net<bool>& reset_out() {
        return reset_out_;
    }

    // What a power-on does to the RAM and to the cache's arrays. The board calls it for the first one.
    void fill_undefined_ram(uint32_t salt);
    // A reset of cause `cause`, now. Nothing without a supply. For Machine::on_reset_request and Pll::on_reset.
    void mcu_reset(uint8_t cause);
    // The same, for a cause outside the core.
    void pulse_reset(uint8_t cause) {
        mcu_reset(cause);
    }
    common::FaultPointBase& pulse_point() {
        return pulse_fault_;
    }

    // The program has jumped into a boot loader that is not in the simulated flash: the core stops. After the time set
    // here the boot loader's software reset starts the application again; negative, the default, is never.
    void enter_bootloader();
    void set_boot_return(double seconds) {
        boot_return_ = seconds;
    }
    bool in_boot() const {
        return boot_at_ != kNever || boot_stay_;
    }

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;
    std::span<const mcore::DeviceRegister> registers() const override {
        return kRegisters;
    }

   private:
    bool has_supply() const {
        return good_ == nullptr || good_->level();
    }
    void power_up(uint32_t salt);
    void power_lost();
    void end_reset(uint8_t cause);
    void cancel_pending();

    static constexpr uint32_t kBlockSize = 16;

    common::FaultAction pulse_fault_;
    const common::Net<bool>* good_ = nullptr;
    std::function<uint64_t()> external_due_;
    std::function<void()> external_taken_;
    common::Net<bool> reset_out_;

    mcore::RegisterBytes regs_{kBlockSize};
    uint64_t release_at_ = kNever;  // the end of a software reset's hold
    uint8_t held_cause_ = 0;
    double boot_return_ = -1;
    uint64_t boot_at_ = kNever;  // the boot loader's reset
    bool boot_stay_ = false;
};

}  // namespace sim::sc560002
