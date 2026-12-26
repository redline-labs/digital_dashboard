// The CAN controller (data sheet, "Controller Area Network - CAN"): six message objects (MObs) behind a page register,
// the bit timing, transmission and reception with the time a frame takes on the wire, frame-buffer reception, the
// interrupts and the CAN timer.
//
// The wire is modelled here, on the controller's side of the CanBus: frames from the outside queue up and go over it
// one at a time, at the programmed bit rate and after arbitration against this controller's own. The host hands over all
// frames of a time slice at one instant; without the queue they would arrive on top of each other and overrun MObs a
// real bus gives the firmware time to empty.
//
// Not modelled: stuff bits, and errors of any kind -- every frame is acknowledged, TEC and REC stay 0 -- so an
// interrupt or a state that follows from an error never comes. Automatic reply, time-triggered and test modes are model
// gaps.
#pragma once

#include <array>
#include <cstdint>
#include <deque>

#include "avr/machine.h"
#include "common/can_bus.h"

namespace sim::atmega32c1 {

inline constexpr size_t kMobs = 6;

class Can final : public avr::Device, public common::CanNode {
   public:
    Can();

    // The bus this controller is on (attached by the board).
    void attach_bus(common::CanBus& bus);

    // Bits per second the timing registers give; 0 while the controller is off the bus.
    uint32_t bit_rate() const;
    uint64_t frames_sent() const {
        return sent_;
    }
    uint64_t frames_received() const {
        return received_;
    }
    // Frames from the bus no MOb took, or that came while the controller was off it.
    uint64_t frames_missed() const {
        return missed_;
    }

    // CanNode
    bool receive(const common::CanFrame& frame, const common::CanNode& from, uint64_t now) override;

    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void reset() override;
    uint8_t read(uint16_t address) override;
    uint8_t peek(uint16_t address) override;
    void write(uint16_t address, uint8_t value) override;
    void attach(avr::Machine& machine) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    struct Mob {
        uint8_t status = 0;   // CANSTMOB
        uint8_t control = 0;  // CANCDMOB
        // As the registers: [0] is CANIDT4 / CANIDM4, [3] CANIDT1 / CANIDM1
        std::array<uint8_t, 4> tag{};
        std::array<uint8_t, 4> mask{};
        std::array<uint8_t, 8> data{};
        uint16_t stamp = 0;
        bool enabled = false;
        uint8_t unused = 0;  // (common/snapshot_io.h)
    };
    static common::CanFrame frame_of(const Mob& mob);
    static void set_tag(Mob& mob, const common::CanFrame& frame);
    static bool accepts(const Mob& mob, const common::CanFrame& frame);

    Mob* selected();  // by CANPAGE; null past the last
    bool enabled() const;
    uint64_t bit_cycles() const;
    void enable(uint64_t now);
    void disable();
    void write_general(uint8_t value, uint64_t now);
    void write_page_register(uint16_t address, uint8_t value);
    void arbitrate(uint64_t now);  // starts the next frame, if there is one and the bus is free
    void finish(uint64_t now);     // the frame on the wire is over
    void deliver(const common::CanFrame& frame);
    uint64_t timer_step() const;
    uint16_t timer(uint64_t now) const;
    // The registers that follow from the MObs: the page window, CANEN, CANSIT, CANHPMOB, CANGIT and the interrupt lines
    void refresh();

    common::CanBus* bus_ = nullptr;
    std::array<Mob, kMobs> mobs_{};

    enum class Wire : uint8_t { Idle, Sending, Receiving };
    Wire wire_ = Wire::Idle;
    size_t sender_ = 0;           // the MOb whose frame it is, Sending
    common::CanFrame on_wire_;
    uint64_t wire_event_ = kNever;  // the end of the frame on the wire, or when the bus is free for the next
    uint64_t free_at_ = 0;
    uint64_t online_at_ = kNever;   // ENFG goes up
    std::deque<common::CanFrame> incoming_;

    uint64_t timer_base_ = 0;
    uint64_t timer_wraps_ = kNever;
    uint8_t timer_high_ = 0;  // CANTIMH as latched by reading CANTIML

    uint64_t sent_ = 0;
    uint64_t received_ = 0;
    uint64_t missed_ = 0;
};

}  // namespace sim::atmega32c1
