// An I2C part that is a bank of 8-bit registers behind a register pointer: the first byte of a write sets the
// pointer, later bytes write registers, a read returns registers; the pointer advances after each byte and wraps.
// This is how most configuration-only parts on a board look (an RF front end, a clock generator, a PMIC), and what
// the board uses for one whose behaviour beyond holding its settings is not modelled.
//
// Registers start from `reset` and keep whatever is written; `fixed` registers always read their value (a chip ID,
// a status that reads "ready"), which is how a board states what the firmware polls for.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "common/i2c_bus.h"

namespace sim::devices {

class I2cRegisters final : public common::I2cTarget {
   public:
    explicit I2cRegisters(std::string name, uint8_t reset = 0, std::vector<std::pair<uint8_t, uint8_t>> fixed = {});

    bool start(bool read) override;
    bool write(uint8_t byte) override;
    uint8_t read(bool last) override;
    void stop() override;

    uint8_t reg(uint8_t index) const {
        return regs_[index];
    }
    const std::string& name() const {
        return name_;
    }

    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);

   private:
    std::string name_;
    std::array<uint8_t, 256> regs_{};
    std::array<bool, 256> fixed_{};
    uint8_t pointer_ = 0;
    bool addressed_ = false;  // the first byte of this write was the pointer
};

}  // namespace sim::devices
