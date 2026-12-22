// The digital I/O ports B, C, D and E. An output pin is at its PORT bit; an input is at the level the board drives it to,
// or, driven by nobody, at its pull-up (PORT set and MCUCR.PUD clear). Undriven without a pull-up reads 0.
//
// A peripheral that takes a pin over (a timer's compare output, the CAN pins) is not seen here: the pin still reads as
// its port says, and the board asks the timer for the duty. The pin-change and external interrupts are not modelled.
#pragma once

#include <array>
#include <functional>
#include <optional>

#include "avr/machine.h"

namespace sim::atmega32c1 {

enum class Port : uint8_t { B, C, D, E };

struct Pin {
    Port port = Port::B;
    uint8_t bit = 0;
    constexpr bool operator==(const Pin&) const = default;
};

class Ports final : public avr::Device {
   public:
    Ports() : Device("ports") {
    }

    // The board drives an input high or low, or lets go of it (nullopt).
    void drive(Pin pin, std::optional<bool> level);
    // The pins again, after the pull-ups changed.
    void refresh();
    // What the pin is at.
    bool level(Pin pin) const;
    bool is_output(Pin pin) const;
    uint8_t outputs(Port port) const;  // a port's pins that are outputs: DDR
    // The levels of a port's pins changed because the CPU wrote PORT or PIN, or DDR was written. `now` is the time of
    // the write. Until listen() says otherwise, every change of a level is reported.
    std::function<void(Port port, uint8_t before, uint8_t after, uint64_t now)> on_output;

    // The board cares only for these pins' rising and falling edges. Firmware that shifts data out by hand moves pins
    // most of the time, and nearly all of those moves mean nothing until a clock's edge.
    void listen(Port port, uint8_t rising, uint8_t falling);

    void write(uint16_t address, uint8_t value) override;
    void write_bit(uint16_t address, uint8_t bit, bool set) override;
    void attach(avr::Machine& machine) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    uint8_t levels(size_t port) const;
    void update(size_t port);  // the PIN register
    void set_quiet_bits(size_t port);

    struct Outside {
        uint8_t driven = 0;
        uint8_t level = 0;
    };
    std::array<Outside, 4> outside_{};
    struct Edges {
        uint8_t rising = 0xFF;
        uint8_t falling = 0xFF;
    };
    std::array<Edges, 4> listened_{};  // the board's wiring, not state
};

}  // namespace sim::atmega32c1
