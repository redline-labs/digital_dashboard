// A small serial EEPROM with one address byte: the ST M95xxx family up to 4 Kbit, and the parts compatible with it, with
// the identification page of the -D variants.
//
// READ, WRITE (within a page, wrapping), RDSR, WRSR with the block protection, WREN, WRDI, and RDID / WRID. A write is
// done at the deselect, at once: WIP never reads set. WREN and WRDI take effect whatever is clocked after their opcode;
// the data sheet wants the deselect after exactly eight clocks, and a master that can only send 16 bits gets away with
// it on the real part. An opcode the model does not know is logged once and answers FFh.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "common/spi_bus.h"

namespace sim::devices {

struct SpiEepromConfig {
    uint32_t page = 16;
    std::array<uint8_t, 3> id{0x20, 0x00, 0x09};  // the identification page's first bytes: ST, SPI, 2^9 bytes
};

class SpiEeprom final : public common::SpiTarget {
   public:
    // `storage`: 128, 256 or 512 bytes the owner keeps.
    SpiEeprom(SpiEepromConfig config, std::span<uint8_t> storage);

    void select(bool selected) override;
    uint8_t exchange(uint8_t out) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

    // After a write changed the storage.
    std::function<void()> on_change;

    uint8_t status() const {
        return status_;
    }

   private:
    void finish();
    bool is_protected(uint32_t address) const;

    SpiEepromConfig config_;
    std::span<uint8_t> storage_;
    std::array<uint8_t, 16> id_page_{};

    bool selected_ = false;
    uint8_t opcode_ = 0;
    uint32_t count_ = 0;  // bytes since the select
    uint32_t address_ = 0;
    uint8_t status_ = 0;
    std::array<uint8_t, 32> written_{};  // a write's bytes, by place in the page
    uint32_t written_mask_ = 0;
};

}  // namespace sim::devices
