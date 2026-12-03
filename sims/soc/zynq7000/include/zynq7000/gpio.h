// The Zynq's GPIO controller (UG585 v1.7 chapter 14, registers in appendix B.19): MIO pins 0-53 in banks 0 and 1,
// EMIO 54-117 in banks 2 and 3.
//
// A pin reads (DATA_RO) what drives it: the controller's own output when DIRM and OEN make it one, otherwise the
// level the board puts on it with set_input(). A pin nothing drives reads 0 until the board says otherwise -- so a
// strap or a button the firmware reads at start-up is the board's to set, and an unset one shows as a read of a
// floating pin. Interrupts: edge (one or both) and level, either polarity, INT_STAT write-one-to-clear, a level
// interrupt reasserting while the level holds.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "common/irq_line.h"
#include "common/mmio.h"

namespace sim::zynq7000 {

class Gpio final : public common::MmioDevice {
   public:
    static constexpr unsigned kBanks = 4;
    static constexpr unsigned kPins = 118;

    Gpio();

    common::IrqLine irq;
    // An output pin's level changed: (pin, level).
    std::function<void(unsigned, bool)> on_output;

    // The level the board drives onto a pin; ignored while the controller drives it itself.
    void set_input(unsigned pin, bool level);
    // What the pin is at: the controller's output if it drives it, else the board's level.
    bool pin(unsigned pin) const;

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    struct Bank {
        uint32_t data = 0, dirm = 0, oen = 0, mask = 0, status = 0, type = 0, polarity = 0, any = 0;
        uint32_t input = 0;  // the board's levels
    };

    uint32_t read_word(uint32_t offset) const;
    uint32_t levels(const Bank& b) const;
    void set_data(unsigned bank, uint32_t data);
    void sense(unsigned bank, uint32_t before);
    void update();

    std::array<Bank, kBanks> banks_{};
    bool level_ = false;
};

}  // namespace sim::zynq7000
