// The Zynq's UART (Cadence IP; UG585 v1.7 chapter 19, registers in appendix B.33).
//
// Transmit is immediate: a byte written to the FIFO while the transmitter is enabled goes to the sink at once and
// the FIFO reads empty again, so a console's transcript does not depend on the baud rate being modelled right. Bytes
// written while it is disabled wait in the FIFO (64 deep) and go when it is enabled.
//
// Receive is paced: bytes from the host queue outside the part and enter the RX FIFO one character time apart (ten
// bit times at the rate BAUDGEN, BAUDDIV and the mode's clock select give from the reference clock), so a pasted line
// arrives as a line would. A byte that finds the FIFO full is lost and sets ROVR, as on the part. The receiver
// timeout counts RXTOUT x 4 bit times from the last byte received.
//
// The interrupt status register latches the FIFO conditions whenever they hold (so clearing TEMPTY while the FIFO is
// still empty sets it again) and the events (TIMEOUT, ROVR, TOVR) when they happen; the interrupt line is ISR & IMR.
// Echo and loopback channel modes, parity and framing are not modelled (logged once).
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "common/irq_line.h"
#include "common/mmio.h"

namespace sim::zynq7000 {

class Uart final : public common::MmioDevice {
   public:
    static constexpr unsigned kFifo = 64;

    // `ref_hz`: the UART reference clock (UART_CLK_CTRL's output).
    Uart(std::string name, uint64_t ref_hz);

    // Each byte the transmitter sends.
    std::function<void(uint8_t)> on_transmit;
    common::IrqLine irq;

    // Bytes arriving on the RX pin, from now on.
    void receive(const std::vector<uint8_t>& bytes);

    uint32_t read(uint32_t offset, unsigned size) override;
    uint32_t peek(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

    // The core ticks one bit takes now (0 while the baud generator is off).
    uint64_t bit_ticks() const;

   private:
    uint32_t read_word(uint32_t offset, bool side_effects);
    uint32_t status() const;
    bool rx_enabled() const;
    bool tx_enabled() const;
    void drain_tx();
    void update();
    uint64_t now() const {
        return host ? host->now() : 0;
    }

    uint64_t ref_hz_;
    uint32_t cr_ = 0, mr_ = 0, imr_ = 0, isr_ = 0, baudgen_ = 0, rxtout_ = 0, rxwm_ = 0, modemcr_ = 0, bauddiv_ = 0,
             flowdel_ = 0, txwm_ = 0;
    std::deque<uint8_t> rx_, tx_;
    std::deque<uint8_t> line_;     // arriving, not yet in the FIFO
    uint64_t line_next_ = kNever;  // when the next of them enters
    uint64_t timeout_at_ = kNever;
    bool level_ = false;
};

}  // namespace sim::zynq7000
