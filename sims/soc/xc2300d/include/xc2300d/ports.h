// The general purpose ports. A pin is an input or an output (its IOCR); an input reads what the board puts on the pin, an
// output what Pn_OUT holds. A pin given to a peripheral is not driven here: a board that wants a PWM or a serial line
// asks the peripheral for it.
#pragma once

#include <array>
#include <functional>

#include "c166/machine.h"

namespace sim::xc2300d {

enum class Port : uint8_t { P2 = 2, P5 = 5, P6 = 6, P10 = 10 };

class Ports final : public c166::Device {
   public:
    Ports();

    // The levels the board puts on the pins of `mask`, until it changes them.
    void set_input(Port port, uint16_t mask, uint16_t levels);
    // The levels at the pins.
    uint16_t pins(Port port) const;
    // The pins driven by Pn_OUT, and what they are driven to.
    uint16_t driven(Port port) const;

    // After any change of what the pins of a port read.
    std::function<void(Port port, uint16_t before, uint16_t after)> on_pins;

    void attach(c166::Machine& machine) override;
    void reset() override;
    void write(uint32_t address, uint16_t value, uint16_t mask) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    void refresh(size_t index);
    std::array<uint16_t, 11> external_{};  // by port number
};

}  // namespace sim::xc2300d
