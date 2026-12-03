// The Zynq's I2C controller (Cadence IP; UG585 v1.7 chapter 20, registers in appendix B.18), master mode, on a
// common::I2cBus.
//
// A transfer happens when the address register is written, at once rather than at the SCL rate: a write sends what is
// in the transmit FIFO, a read takes TRANSFER_SIZE bytes into the 16-byte receive FIFO (more as the FIFO is read). A
// part that does not acknowledge its address or a byte ends the transfer with NACK. When the FIFO runs dry the
// controller sends a STOP and sets COMP, unless HOLD is set: then the bus stays held, and bytes written to the FIFO go
// out as they arrive, until HOLD is cleared. CLR_FIFO empties both FIFOs and clears itself.
//
// Slave mode, slave monitor mode and 10-bit addressing are not modelled (logged once). An address nothing answers
// is logged once per address, so a run lists the parts the firmware expects on the bus.
#pragma once

#include <bitset>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "common/i2c_bus.h"
#include "common/irq_line.h"
#include "common/mmio.h"

namespace sim::zynq7000 {

class I2c final : public common::MmioDevice {
   public:
    static constexpr unsigned kFifo = 16;

    explicit I2c(std::string name);

    common::I2cBus bus;
    common::IrqLine irq;

    uint32_t read(uint32_t offset, unsigned size) override;
    uint32_t peek(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    uint32_t read_word(uint32_t offset, bool side_effects);
    void begin();
    void send();
    void receive();
    void finish();
    void nack();
    void update();

    uint32_t cr_ = 0, isr_ = 0, imr_ = 0, addr_ = 0, trans_size_ = 0, pause_ = 0, timeout_ = 0;
    std::deque<uint8_t> tx_, rx_;
    common::I2cTarget* active_ = nullptr;  // addressed and not yet stopped
    bool reading_ = false;
    uint32_t remaining_ = 0;  // bytes of the read still to come
    bool level_ = false;
    std::bitset<128> reported_;
};

}  // namespace sim::zynq7000
