// The general-purpose ports A to D, eight pins each; a pin is an input or an output. For port n from 0:
//
//   +n         PORTx   the output latch
//   +0x0C + n  DDRx    1: an output
//   +0x18 + n  PORTxP  reads the pins; a write sets the latch bits that are 1 in it
//   +0x24 + n  CLRx    a write clears the latch bits that are 0 in it
//
// What the pins are wired to is the board's: it gives the levels of the inputs, and is told when outputs change.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "common/faults.h"
#include "mcore/device.h"

namespace sim::sc560002 {

enum class Port : uint8_t { A, B, C, D };

class Ports : public mcore::Device {
   public:
    static constexpr size_t kPorts = 4;
    static constexpr mcore::DeviceRegister kRegisters[] = {
        {"PORTA", 0x00, 1},  {"PORTB", 0x01, 1},  {"PORTC", 0x02, 1},  {"PORTD", 0x03, 1},
        {"DDRA", 0x0C, 1},   {"DDRB", 0x0D, 1},   {"DDRC", 0x0E, 1},   {"DDRD", 0x0F, 1},
        {"PORTAP", 0x18, 1}, {"PORTBP", 0x19, 1}, {"PORTCP", 0x1A, 1}, {"PORTDP", 0x1B, 1},
    };
    std::span<const mcore::DeviceRegister> registers() const override {
        return kRegisters;
    }
    static mcore::Placement placement(uint32_t base) {
        return {.base = base, .size = 0x1'0000};
    }

    // `levels` are those the board drives the pins of A, B, C and D to, until set_input() changes them.
    explicit Ports(const std::array<uint8_t, kPorts>& levels, const common::FaultSite& site = {});

    // The level the board drives the pins of `mask` to. An output does not show it.
    void set_input(Port port, uint8_t mask, bool high);
    // The levels on the pins: an output's latch, an input's level from the board, or what a fault holds them at.
    uint8_t pins(Port port) const;
    // After a register write or a reset that changed the pins of a port: what they were and are.
    std::function<void(Port port, uint8_t before, uint8_t after)> on_pins;

    // The fault point of a port's pins, for a caller that attaches its faults directly.
    common::FaultPointBase& input_point(Port port) {
        return pin_faults_[size_t(port)];
    }

    // The board's levels, and a fault's, stay.
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;
    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;

   private:
    using Levels = std::array<uint8_t, kPorts>;

    common::FaultPoint<common::StuckBits> pin_fault(const common::FaultSite& site, size_t port);
    Levels all_pins() const;
    void tell_changes(const Levels& before) const;

    mcore::RegisterBytes bytes_;
    Levels inputs_;
    std::array<common::StuckBits, kPorts> held_{};  // by the faults
    std::array<common::FaultPoint<common::StuckBits>, kPorts> pin_faults_;
};

}  // namespace sim::sc560002
