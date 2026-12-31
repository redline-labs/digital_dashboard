// The CAN controller (S12MSCANV3, $0140-$017F): initialisation, the bit timing, eight bytes of acceptance filters, a
// receiver five messages deep, three transmit buffers behind one window with local priority, abort, sleep and
// wake-up, listen-only and loop-back. The message buffer, the filters and the timing are common to every MSCAN
// (mscan/buffer.h).
//
// A transmission takes the frame's time on the wire; the frame reaches the other nodes when it ends, whether or not one
// of them takes it. The bus never errs: the error counters read 0, and the status bits say error-active. Time stamps are
// not modelled.
#pragma once

#include <array>
#include <cstdint>

#include "common/can_bus.h"
#include "common/irq_line.h"
#include "hcs12/periph.h"
#include "mscan/buffer.h"

namespace sim::mc9s12p {

class Mscan final : public hcs12::Periph, public common::CanNode {
   public:
    static constexpr size_t kReceiveDepth = 5;

    Mscan() : hcs12::Periph("can", common::Timing::Timed) {
    }

    common::IrqLine wakeup_irq;
    common::IrqLine error_irq;
    common::IrqLine receive_irq;
    common::IrqLine transmit_irq;

    void attach(common::CanBus& bus);

    // What the timing registers select, 0 while the controller is off the bus.
    uint32_t bit_rate() const;
    bool on_bus() const;  // enabled, and not in initialisation mode
    bool sleeping() const;

    uint64_t frames_sent() const {
        return sent_;
    }
    uint64_t frames_received() const {
        return received_;
    }
    // Lost to a full receiver, or to waking up.
    uint64_t frames_missed() const {
        return missed_;
    }

    bool receive(const common::CanFrame& frame, const common::CanNode& from, uint64_t now) override;

    uint64_t next_event() const override {
        return tx_done_;
    }
    void sync(uint64_t now) override;
    void reset() override;
    uint8_t read(uint16_t offset) override;
    void write(uint16_t offset, uint8_t value) override;
    std::span<const hcs12::DeviceRegister> registers() const override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    using Buffer = std::array<uint8_t, mscan::kBufferBytes>;
    struct Received {
        Buffer bytes{};
        uint8_t hit = 0;
    };

    uint8_t filter_mode() const;
    void write_control0(uint8_t value, uint64_t now);
    void enter_initialisation();
    bool take(const common::CanFrame& frame);
    void start_next_transmission(uint64_t now);
    void maybe_sleep();
    int selected() const;  // the transmit buffer behind the window, -1 if none
    void update_irqs(uint64_t now);

    common::CanBus* bus_ = nullptr;
    std::array<uint8_t, 0x20> regs_{};
    std::array<Buffer, mscan::kTransmitBuffers> tx_{};
    std::array<Received, kReceiveDepth> fifo_{};
    uint8_t waiting_ = 0;  // messages in fifo_, the oldest in front
    int8_t sending_ = -1;
    bool enabled_once_ = false;
    uint64_t tx_done_ = kNever;
    uint64_t sent_ = 0;
    uint64_t received_ = 0;
    uint64_t missed_ = 0;
};

}  // namespace sim::mc9s12p
