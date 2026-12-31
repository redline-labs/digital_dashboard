// The port integration module: ports A, B, E, T, S, M, P, J and AD as latches, directions, pulls and pins, with the
// key wake-up flags of P and J. What a pin's peripheral does with it (CAN's TXD, a timer channel) is the peripheral's
// own; the routing registers are storage.
#pragma once

#include <array>
#include <cstdint>

#include "common/irq_line.h"
#include "hcs12/periph.h"

namespace sim::mc9s12p {

enum class Port : uint8_t { A, B, E, T, S, M, P, J, Ad0, Ad1 };
inline constexpr size_t kPorts = 10;

class Ports final : public hcs12::Periph {
   public:
    // Device offsets: $0000-$001F as they are, $0240-$027F from $20 on.
    static constexpr uint16_t kUpper = 0x20;
    static constexpr uint16_t kRegisters = kUpper + 0x40;

    Ports() : hcs12::Periph("ports") {
    }

    common::IrqLine port_j_irq;
    common::IrqLine port_p_irq;

    // What is outside drives a pin, or lets it go. (Unconnected, it is at its pull's level.)
    void drive(Port port, int pin, bool level);
    void release(Port port, int pin);
    // The levels on the pins.
    uint8_t pins(Port port) const;
    // The pins that are outputs.
    uint8_t outputs(Port port) const;

    void reset() override;
    uint8_t read(uint16_t offset) override;
    void write(uint16_t offset, uint8_t value) override;
    std::span<const hcs12::DeviceRegister> registers() const override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    void pins_changed(Port port, uint8_t before);
    void update_irqs();

    std::array<uint8_t, kRegisters> regs_{};
    std::array<uint8_t, kPorts> driven_{};
    std::array<uint8_t, kPorts> levels_{};
};

}  // namespace sim::mc9s12p
