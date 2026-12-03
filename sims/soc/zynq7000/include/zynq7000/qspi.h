// The Zynq's Quad-SPI controller (UG585 v1.7 chapter 12, registers in appendix B.20) in I/O mode, with one flash on
// chip select 0.
//
// A TX FIFO entry is a word and its width: TXD0 sends four bytes, TXD1/2/3 the low one, two or three. The bytes shift
// out at once, low byte first, each answered by the part, and each entry leaves one in the RX FIFO -- a part word's
// bytes at its top end, as the shift register leaves them. With manual start they shift on MAN_START_COM; otherwise
// as soon as they are written. The chip select is PCS with manual CS, or held for each burst without.
//
// Linear mode is the SoC's mapped window over the same storage, not this model. Dual-parallel and stacked
// configurations, big-endian FIFO order and slave mode are not modelled (logged once).
#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "common/irq_line.h"
#include "common/mmio.h"
#include "common/spi_bus.h"

namespace sim::zynq7000 {

class Qspi final : public common::MmioDevice {
   public:
    static constexpr size_t kFifo = 63;

    Qspi();

    common::IrqLine irq;
    common::SpiTarget* flash = nullptr;  // the part on chip select 0; the board wires it

    uint32_t read(uint32_t offset, unsigned size) override;
    uint32_t peek(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    struct Entry {
        uint32_t word;
        uint8_t bytes;
    };

    uint32_t read_word(uint32_t offset, bool side_effects);
    uint32_t status() const;
    void push(uint32_t word, uint8_t bytes);
    void shift();
    void select(bool selected);
    void update();
    bool manual_cs() const;

    uint32_t cr_ = 0, isr_ = 0, imr_ = 0, en_ = 0, delay_ = 0, idle_ = 0, tx_thres_ = 0, rx_thres_ = 0, gpio_ = 0,
             loopback_ = 0, lqspi_cfg_ = 0;
    std::deque<Entry> tx_;
    std::deque<uint32_t> rx_;
    bool selected_ = false, level_ = false;
};

}  // namespace sim::zynq7000
