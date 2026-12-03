// A 16550-compatible UART (the National PC16550D register set, as Xilinx's AXI UART 16550 and most soft UARTs
// implement it), with registers `stride` bytes apart.
//
// Transmit is immediate: a byte written to THR goes to on_transmit (or, in loopback, back into the receiver) and THR
// reads empty again. Receive is paced: receive() queues bytes on the line and each arrives a character time after the
// last, at the rate the divisor latch and the reference clock set. The 16-byte receive FIFO, its trigger level, the
// character timeout (four character times with data below the trigger and no read), the interrupt priority in IIR,
// and loopback (MCR bit 4: THR to RBR, and MCR's outputs onto MSR's inputs) are modelled. Parity, framing and break
// are not -- a byte is a byte.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "common/irq_line.h"
#include "common/mmio.h"

namespace sim::peripherals {

class Ns16550 final : public common::MmioDevice {
   public:
    static constexpr size_t kFifo = 16;

    Ns16550(std::string name, uint64_t ref_hz, unsigned stride = 4);

    common::IrqLine irq;
    std::function<void(uint8_t)> on_transmit;

    // Bytes arriving on RX, paced at the programmed rate.
    void receive(const std::vector<uint8_t>& bytes);
    // Core ticks per character (ten bits), or 0 while the divisor is 0.
    uint64_t char_ticks() const;

    uint32_t read(uint32_t offset, unsigned size) override;
    uint32_t peek(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    uint8_t read_reg(unsigned index, bool side_effects);
    void write_reg(unsigned index, uint8_t value);
    void arrive(uint8_t byte, uint64_t at);
    uint8_t iir() const;
    uint8_t lsr() const;
    void update();
    bool fifo() const {
        return (fcr_ & 1) != 0;
    }
    size_t trigger() const;
    uint64_t now() const {
        return host ? host->now() : 0;
    }

    uint64_t ref_hz_;
    unsigned stride_;
    uint8_t ier_ = 0, fcr_ = 0, lcr_ = 0, mcr_ = 0, scr_ = 0, dll_ = 0, dlm_ = 0;
    bool overrun_ = false, thre_pending_ = false, timeout_ = false, level_ = false;
    uint8_t msr_delta_ = 0;
    std::deque<uint8_t> rx_, line_;
    uint64_t line_next_ = kNever, timeout_at_ = kNever;
};

}  // namespace sim::peripherals
