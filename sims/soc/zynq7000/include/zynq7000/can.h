// The Zynq's CAN controller (UG585 v1.7, chapter 18; the same IP as the ZynqMP's): configuration, normal, loopback,
// snoop and sleep modes, the bit timing, a 64-frame transmit FIFO and the high-priority buffer (which goes first),
// a 64-frame receive FIFO behind the four acceptance filters, the receive timestamp, and the interrupts. Error
// counters and error states are not modelled (the bus here never errs): ECR and ESR read 0 and the controller is
// always error active.
//
// The controller is a CanNode on a CanBus. A transmission takes the frame's time on the wire at the programmed bit
// rate and reaches the other nodes when it completes; a frame from the bus arrives when it is sent. In loopback the
// controller receives its own frames and the bus sees none; in snoop mode it receives and never transmits.
//
// The FIFOs are written and read a frame at a time, as the four words ID, DLC, DATA1, DATA2: writing DATA2 commits a
// frame, and reading the receive FIFO's DATA2 takes one.
#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "common/can_bus.h"
#include "common/irq_line.h"
#include "common/mmio.h"

namespace sim::zynq7000 {

namespace can {
// Registers
inline constexpr uint32_t kSrr = 0x00, kMsr = 0x04, kBrpr = 0x08, kBtr = 0x0C, kEcr = 0x10, kEsr = 0x14, kSr = 0x18,
                          kIsr = 0x1C, kIer = 0x20, kIcr = 0x24, kTcr = 0x28, kWir = 0x2C, kTxFifo = 0x30,
                          kTxHpb = 0x40, kRxFifo = 0x50, kAfr = 0x60, kAfmr1 = 0x64;  // AFMRn/AFIRn every 8 bytes
// SRR, MSR
inline constexpr uint32_t kSrst = 1u << 0, kCen = 1u << 1;
inline constexpr uint32_t kSleep = 1u << 0, kLback = 1u << 1, kSnoop = 1u << 2;
// SR
inline constexpr uint32_t kSrConfig = 1u << 0, kSrLback = 1u << 1, kSrSleep = 1u << 2, kSrNormal = 1u << 3,
                          kSrBidle = 1u << 4, kSrBbsy = 1u << 5, kSrErrorActive = 1u << 7, kSrTxbfll = 1u << 9,
                          kSrTxfll = 1u << 10, kSrSnoop = 1u << 12;
// ISR, IER, ICR
inline constexpr uint32_t kTxok = 1u << 1, kTxfll = 1u << 2, kTxbfll = 1u << 3, kRxok = 1u << 4, kRxuflw = 1u << 5,
                          kRxoflw = 1u << 6, kRxnemp = 1u << 7, kWkup = 1u << 11, kRxfwmfll = 1u << 12,
                          kTxfwmemp = 1u << 13, kTxfemp = 1u << 14;
inline constexpr uint32_t kIrqMask = 0x7FFF;
inline constexpr size_t kFifo = 64;

// A frame's four words as the FIFOs hold them.
struct Words {
    uint32_t id = 0, dlc = 0, data1 = 0, data2 = 0;
};
// The ID word: a standard frame's identifier in IDH[31:21] and RTR in SRRRTR[20]; an extended one's top 11 bits in
// IDH, SRR set, IDE[19], its low 18 bits in IDL[18:1] and RTR[0]. DLC in [31:28].
Words to_words(const common::CanFrame& frame);
common::CanFrame from_words(const Words& w);
}  // namespace can

class CanPs final : public common::MmioDevice, public common::CanNode {
   public:
    // `ref_hz`: CAN_REF_CLK, the clock the prescaler divides.
    CanPs(std::string name, uint64_t ref_hz);

    common::IrqLine irq;

    void attach(common::CanBus& bus) {
        bus_ = &bus;
        bus.attach(*this);
    }

    // The bit rate BRPR and BTR select (bits/s); 0 in configuration mode.
    uint32_t bit_rate() const;
    uint64_t frames_sent() const {
        return sent_;
    }
    uint64_t frames_received() const {
        return received_;
    }

    // CanNode
    bool receive(const common::CanFrame& frame, const common::CanNode& from, uint64_t now) override;
    common::CanSenderQueue sender_queue() const override {
        return common::CanSenderQueue::InOrder;
    }

    // MmioDevice
    uint32_t read(uint32_t offset, unsigned size) override;
    uint32_t peek(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    uint64_t next_event() const override {
        return tx_done_;
    }
    void sync(uint64_t now) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    enum class Mode : uint8_t { Config, Normal, Loopback, Snoop, Sleep };

    Mode mode() const;
    uint32_t status() const;
    uint32_t read_word(uint32_t offset, bool side_effects);
    bool accepts(uint32_t id_word) const;
    void take(can::Words w, uint64_t now);
    void raise(uint32_t bits);
    void update_fifo_levels();
    void update_irq();
    uint64_t frame_ticks(const common::CanFrame& frame) const;
    uint16_t timestamp(uint64_t now) const;
    void start_next(uint64_t now);
    void soft_reset();
    uint64_t now() const {
        return host ? host->now() : 0;
    }

    uint64_t ref_hz_;
    common::CanBus* bus_ = nullptr;

    uint32_t srr_ = 0, msr_ = 0, brpr_ = 0, btr_ = 0, isr_ = 0, ier_ = 0, wir_ = 0, afr_ = 0;
    uint32_t afmr_[4] = {}, afir_[4] = {};
    can::Words tx_stage_, hpb_stage_;
    std::deque<can::Words> tx_fifo_, rx_fifo_;
    bool hpb_full_ = false;
    can::Words hpb_;
    bool in_flight_ = false;
    can::Words flight_;
    uint64_t tx_done_ = kNever;
    uint64_t ts_anchor_ = 0;  // the tick the timestamp counter was last cleared at
    bool level_ = false;
    uint64_t sent_ = 0, received_ = 0;
};

}  // namespace sim::zynq7000
