// The edge port: pins 0 to 2, each an input or an output, and an interrupt input for a low level or for edges.
//
//   +0 EPPAR  two bits a pin, pin n at 2n+1:2n: 00 low level, 01 rising edge, 10 falling, 11 both
//   +2 EPDDR  1: an output
//   +3 EPIER  interrupt enables
//   +4 EPDR   the output latch
//   +5 EPPDR  the pins; read only
//   +6 EPFR   set by the selected edge, on an output too; 1 clears. A pin with 00 leaves its flag alone
//
// +0 to +3 are for supervisors only. A pin requests its interrupt while its flag is set or, with 00, while it is low.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "common/irq_line.h"
#include "mcore/device.h"

namespace sim::sc560002 {

class EdgePort : public mcore::Device {
   public:
    static constexpr unsigned kPins = 3;
    // The interrupt controller's source for pin 0; the others follow.
    static constexpr int kFirstSource = 51;
    static constexpr mcore::DeviceRegister kRegisters[] = {
        {"EPPAR", 0, 2}, {"EPDDR", 2, 1}, {"EPIER", 3, 1}, {"EPDR", 4, 1}, {"EPPDR", 5, 1}, {"EPFR", 6, 1},
    };
    std::span<const mcore::DeviceRegister> registers() const override {
        return kRegisters;
    }
    static mcore::Placement placement(uint32_t base) {
        return {.base = base, .size = 0x1'0000, .supervisor = {{0, 4}}};
    }

    // `levels` are those the board drives pins 0 to 2 to, a bit each, until set_input() changes them.
    explicit EdgePort(uint8_t levels);

    void connect_irq(common::IrqSink& sink);
    common::IrqLine& irq_line(unsigned pin) {
        return lines_.at(pin);
    }

    void set_input(unsigned pin, bool level);
    uint8_t pins() const;
    uint8_t flags() const {
        return flags_;
    }
    // The pins that request their interrupt.
    uint8_t requests() const;

    // The board's levels stay. What a reset does to the pins is no edge.
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;
    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;

   private:
    enum class Reg : uint32_t {
        AssignmentHigh = 0,  // of pins 4 to 7, which the part does not have
        AssignmentLow = 1,
        Direction = 2,
        InterruptEnable = 3,
        Data = 4,
        Pins = 5,
        Flags = 6,
    };

    uint8_t read_byte(uint32_t offset) const;
    void write_byte(uint32_t offset, uint8_t value);
    // Sets the flags of the edges since the pins were `before`.
    void pins_changed(uint8_t before);
    void update_requests();

    uint8_t assignment_ = 0;
    uint8_t direction_ = 0;
    uint8_t interrupt_enable_ = 0;
    uint8_t data_ = 0;
    uint8_t flags_ = 0;
    uint8_t inputs_;
    std::array<common::IrqLine, kPins> lines_;
};

}  // namespace sim::sc560002
