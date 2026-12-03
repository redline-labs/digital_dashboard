// The system-level control registers (UG585 v1.7 chapter 4.3, registers in appendix B.28).
//
// Storage, behind the lock: writes while locked are dropped (logged once), as on the part. A few registers read what
// the hardware would rather than what was written: the PLLs are locked and stable, DDR IOB calibration is done, and
// the boot mode and ID code are the board's straps and the part's. OCM_CFG moves the on-chip memory
// (on_ocm_cfg). The clock, MIO and I/O-buffer registers configure what is not modelled at the electrical level, so
// they are storage by design and do not log.
#pragma once

#include <bit>
#include <cstdint>
#include <functional>
#include <vector>

#include "common/mmio.h"
#include "common/registers.h"

namespace sim::zynq7000 {

namespace slcr {
inline constexpr uint32_t kLock = 0x004, kUnlock = 0x008, kLockStatus = 0x00C;
inline constexpr uint32_t kLockKey = 0x767B, kUnlockKey = 0xDF0D;
inline constexpr uint32_t kPllStatus = 0x10C;
inline constexpr uint32_t kCpuResetControl = 0x244, kRebootStatus = 0x258, kBootMode = 0x25C;
inline constexpr uint32_t kIdCode = 0x530;
inline constexpr uint32_t kOcmConfig = 0x910;
inline constexpr uint32_t kDciStatus = 0xB74;
}  // namespace slcr

class Slcr final : public common::MmioDevice {
   public:
    // `id_code`: PSS_IDCODE; `boot_mode`: BOOT_MODE's strap bits.
    Slcr(uint32_t id_code, uint32_t boot_mode);

    // OCM_CFG was written (the RAM_HI bits, 3:0).
    std::function<void(uint32_t ram_hi)> on_ocm_cfg;

    bool locked() const {
        return locked_;
    }
    // The stored value, as firmware last wrote it (or the BootROM did).
    uint32_t get(uint32_t offset) const {
        return regs_.get32(offset);
    }
    // A write as the BootROM makes it (whatever the lock).
    void set(uint32_t offset, uint32_t value);
    void lock(bool on) {
        locked_ = on;
    }

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    uint32_t read_word(uint32_t offset) const;
    void store(uint32_t offset, uint32_t value);

    uint32_t id_code_, boot_mode_;
    common::RegisterFile<std::endian::little> regs_{0x1000};
    bool locked_ = true;
};

}  // namespace sim::zynq7000
