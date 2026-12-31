// The MC9S12P32's flash and its controller (S12FTMRC, $0100-$0113): 32 KB of P-Flash at global $3_8000 and 4 KB of
// D-Flash at $0_4400, the command interface with its checks and times, protection, and the configuration field at
// $3_FF08 that reset loads from (protection, options, security).
//
// The array changes when a command ends. Not modelled: that the P-Flash cannot be read while it is being programmed
// (code doing so runs away on the part, and goes on here), ECC, security, margin reads, the backdoor key.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "common/irq_line.h"
#include "hcs12/periph.h"

namespace sim::mc9s12p {

inline constexpr uint32_t kPFlashBase = 0x3'8000;
inline constexpr uint32_t kPFlashSize = 0x8000;
inline constexpr uint32_t kDFlashBase = 0x0'4400;
inline constexpr uint32_t kDFlashSize = 0x1000;
inline constexpr uint32_t kPFlashSector = 512;
inline constexpr uint32_t kDFlashSector = 256;

class FlashController final : public hcs12::Periph {
   public:
    FlashController();

    // command complete (CCIF with CCIE)
    common::IrqLine command_irq;

    // Global addresses changed: the memory map shows them again.
    std::function<void(uint32_t global, uint32_t size)> changed;

    std::span<const uint8_t> pflash() const {
        return pflash_;
    }
    std::span<const uint8_t> dflash() const {
        return dflash_;
    }
    // An image put in from outside, before a reset. Throws std::invalid_argument unless it is the whole array.
    void load_pflash(std::span<const uint8_t> image);
    void load_dflash(std::span<const uint8_t> image);

    // FOPT as reset loads it: the watchdog's start-up settings.
    uint8_t option_byte() const {
        return pflash_[0x7F0E];
    }
    uint64_t sectors_erased() const {
        return erased_;
    }
    uint64_t phrases_programmed() const {
        return programmed_;
    }

    uint64_t next_event() const override {
        return done_;
    }
    void sync(uint64_t now) override;
    void reset() override;
    uint8_t read(uint16_t offset) override;
    void write(uint16_t offset, uint8_t value) override;
    std::span<const hcs12::DeviceRegister> registers() const override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    // What a command will have done when it ends.
    struct Work {
        uint32_t address = 0;
        uint32_t size = 0;
        uint8_t command = 0;
        uint8_t unused[7] = {};
    };

    void launch(uint64_t now);
    void finish();
    bool is_protected(uint32_t address, uint32_t size) const;
    void write_protection(uint8_t value);
    // The bytes at a global address, empty unless all of them are flash.
    std::span<uint8_t> at(uint32_t global, uint32_t size);
    uint32_t command_address() const {
        return (uint32_t{fccob_[0][1]} & 3) << 16 | uint32_t{fccob_[1][0]} << 8 | fccob_[1][1];
    }
    void update_irq(uint64_t now);

    std::array<uint8_t, kPFlashSize> pflash_{};
    std::array<uint8_t, kDFlashSize> dflash_{};

    uint8_t fclkdiv_ = 0;
    uint8_t fccobix_ = 0;
    uint8_t fcnfg_ = 0;
    uint8_t fercnfg_ = 0;
    uint8_t fstat_ = 0;
    uint8_t fprot_ = 0;
    uint8_t dfprot_ = 0;
    uint8_t fopt_ = 0;
    uint8_t fsec_ = 0;
    std::array<std::array<uint8_t, 2>, 6> fccob_{};
    Work work_;
    uint64_t done_ = kNever;
    uint64_t erased_ = 0;
    uint64_t programmed_ = 0;
};

}  // namespace sim::mc9s12p
