// An I2C bus between a simulated controller and the parts on it, at the level of the transfer: a START with the
// address and direction (acknowledged or not), bytes each way, a STOP. Electrical detail -- clock stretching,
// arbitration, the bits -- is the controller model's business if it is modelled at all.
//
// A part is an I2cTarget attached at its 7-bit address. Nothing at an address means no acknowledge, which is what a
// controller reports as a NACK; that is also how firmware probing for an optional part sees it missing.
#pragma once

#include <array>
#include <cstdint>

namespace sim::common {

class I2cTarget {
   public:
    // A START (or repeated START) addressed to this part: true to acknowledge.
    virtual bool start(bool read) = 0;
    // A byte from the controller: true to acknowledge.
    virtual bool write(uint8_t byte) = 0;
    // A byte to the controller; `last` when the controller will not acknowledge it (it ends the read).
    virtual uint8_t read(bool last) = 0;
    virtual void stop() = 0;

   protected:
    ~I2cTarget() = default;
};

class I2cBus {
   public:
    void attach(uint8_t address, I2cTarget& target) {
        targets_[address & 0x7F] = &target;
    }
    I2cTarget* at(uint8_t address) const {
        return targets_[address & 0x7F];
    }

   private:
    std::array<I2cTarget*, 128> targets_{};
};

}  // namespace sim::common
