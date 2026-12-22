// The 1 KB data EEPROM: reads at once, writes that take their time and may only start within four cycles of EEMWE. A
// supply that is always there: a write is never cut short. The CPU's halts of 4 cycles for a read and 2 for a write are
// not modelled.
#pragma once

#include <array>
#include <span>

#include "avr/machine.h"

namespace sim::atmega32c1 {

inline constexpr size_t kEepromSize = 1024;

class Eeprom final : public avr::Device {
   public:
    Eeprom();

    // The contents, erased (0xFF) until loaded. They outlive a reset.
    std::span<const uint8_t, kEepromSize> contents() const {
        return cells_;
    }
    // Throws std::invalid_argument if the image is larger; what it does not cover is erased.
    void load_image(std::span<const uint8_t> image);
    void poke(uint16_t address, uint8_t value) {
        cells_.at(address) = value;
    }
    uint64_t writes() const {
        return writes_;
    }

    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void reset() override;
    void write(uint16_t address, uint8_t value) override;
    void attach(avr::Machine& machine) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    void update_line();

    std::array<uint8_t, kEepromSize> cells_;
    uint64_t window_ends_ = kNever;  // EEMWE falls
    uint64_t done_ = kNever;         // the write in progress completes
    uint64_t writes_ = 0;
};

}  // namespace sim::atmega32c1
