// The serial interface: a UART of the HC12 kind on a K-line, through the transceiver, which puts the line back on RXD:
// the SCI receives an echo of every character it sends.
//
//   +0 SCIBDH, +1 SCIBDL  12:0 SBR, the divisor; a bit is 16 x SBR system clocks
//   +2 SCICR1             7 LOOPS, 5 RSRC, 4 M (9 data bits), 3 WAKE, 2 ILT, 1 PE, 0 PT (odd)
//   +3 SCICR2             7 TIE, 6 TCIE, 5 RIE, 4 ILIE, 3 TE, 2 RE, 1 RWU, 0 SBK
//   +4 SCISR1             7 TDRE, 6 TC, 5 RDRF, 4 IDLE, 3 OR, 2 NF, 1 FE, 0 PF
//   +5 SCISR2             0 RAF
//   +6 SCIDRH, +7 SCIDRL  7 R8 and 6 T8, and the low eight bits
//   +9 SCIPORT            0 the level of the RXD pin; its other bits, +8 and +0xA to +0xF are stored bytes
//
// A flag is cleared by reading SCISR1 with it set and then writing (TDRE, TC) or reading (the others) SCIDRL. TE sends
// a preamble first, an idle character.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "common/irq_line.h"
#include "common/kline.h"
#include "mcore/device.h"

namespace sim::sc560002 {

class Sci : public mcore::Device {
   public:
    static constexpr mcore::DeviceRegister kRegisters[] = {
        {"SCIBDH", 0, 1}, {"SCIBDL", 1, 1}, {"SCICR1", 2, 1}, {"SCICR2", 3, 1},  {"SCISR1", 4, 1},
        {"SCISR2", 5, 1}, {"SCIDRH", 6, 1}, {"SCIDRL", 7, 1}, {"SCIPORT", 9, 1},
    };
    std::span<const mcore::DeviceRegister> registers() const override {
        return kRegisters;
    }
    static mcore::Placement placement(uint32_t base) {
        return {.base = base, .size = 0x1'0000};
    }

    // The interrupt controller's source for a received character (RIE, with RDRF or OR). Those of TIE, TCIE and ILIE
    // are not known: they raise nothing.
    static constexpr int kSource = 18;

    explicit Sci(std::shared_ptr<common::KLine> line);

    void connect_irq(common::IrqSink& sink) {
        irq_ = common::IrqLine(&sink, kSource);
    }
    common::IrqLine& irq_line() {
        return irq_;
    }
    const std::shared_ptr<common::KLine>& line() const {
        return line_;
    }

    // Ticks a bit takes now.
    uint32_t bit_ticks() const;
    // Bits of a character: start, 8 or 9 of data (the last may be the parity), stop.
    uint8_t frame_bits() const {
        return nine_bits() ? 11 : 10;
    }

    // Characters sent, received, and received with an error or lost.
    uint64_t tx_chars = 0;
    uint64_t rx_chars = 0;
    uint64_t rx_errors = 0;

    void reset() override;
    uint64_t next_event() const override {
        return next_event_;
    }
    void sync(uint64_t now) override;
    // A character on its way keeps the bit time it started with.
    void core_clock_changed(uint64_t now) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;
    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;

   private:
    enum class Reg : uint8_t {
        BaudHigh = 0,
        BaudLow = 1,
        Control1 = 2,
        Control2 = 3,
        Status1 = 4,
        Status2 = 5,
        DataHigh = 6,
        DataLow = 7,
        Port = 9,
    };

    struct Registers {
        uint8_t baud_high = 0;
        uint8_t baud_low = 4;
        uint8_t control1 = 0;
        uint8_t control2 = 0;
        uint8_t transmit_bit8 = 0;  // T8, where SCIDRH has it
        std::array<uint8_t, 8> bytes_from_8{};
    };

    struct State {
        uint8_t flags = 0xC0;         // SCISR1: TDRE and TC after a reset
        uint8_t flags_seen = 0;       // by its last read: the first half of clearing them
        bool idle_armed = false;      // a character has come since IDLE was last set
        bool preamble_due = false;
        uint16_t transmit_data = 0;   // 9 bits each
        uint16_t receive_data = 0;
        uint64_t shift_end = kNever;  // of what the transmitter shifts out now
        uint64_t idle_from = 0;       // the receiver's input has been 1 since
        uint64_t idle_at = kNever;    // IDLE is set here, if nothing starts before
        uint64_t wake_at = kNever;    // and a sleeping receiver wakes here
        uint64_t now = 0;
        bool sending_break = false;
        std::array<uint8_t, 7> unused{};
    };

    uint32_t divisor() const {
        return (uint32_t(regs_.baud_high & 0x1F) << 8) | regs_.baud_low;
    }
    bool nine_bits() const;
    bool looped() const;
    bool parity_enabled() const;
    bool wakes_at_address_mark() const;
    bool transmitter_on() const;
    bool receiver_on() const;
    bool receiver_asleep() const;
    bool sends_break() const;
    bool transmitter_idle() const {
        return state_.shift_end == kNever;
    }
    // ticks of a character of ones
    uint64_t character_ticks() const;
    uint64_t time_now() const;

    uint8_t read_byte(uint32_t offset);
    uint8_t read_data_low();
    void write_byte(uint32_t offset, uint8_t value);
    void write_control1(uint8_t value);
    void write_control2(uint8_t value);
    void write_data_low(uint8_t value);

    void start_transmitter(uint64_t at);
    uint16_t data_to_send() const;
    void send(const common::LineFrame& character);
    void transmitter_done(uint64_t at);

    // what the receiver hears
    const common::KLine& receiver_input() const;
    void hunt_from_now();
    void receiver_done();
    void latch(const common::UartRx::Char& character, unsigned data_bits);
    void count_idle_from(uint64_t from);
    void wake_receiver();
    void replan();
    // the interrupt and the next event, from the state
    void update();
    void log_baud();

    common::IrqLine irq_;
    std::shared_ptr<common::KLine> line_;
    common::KLine loop_;  // the transmitter's output inside the SCI, for the loop modes
    Registers regs_;
    State state_;
    common::UartRx receiver_;
    uint64_t next_event_ = kNever;
    // what log_baud() logged last
    uint32_t logged_divisor_ = 0;
    uint64_t logged_clock_hz_ = 0;
};

}  // namespace sim::sc560002
