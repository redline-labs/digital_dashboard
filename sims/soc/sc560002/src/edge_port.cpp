#include "sc560002/edge_port.h"

#include "common/snapshot_io.h"
#include "mcore/machine.h"

namespace sim::sc560002 {

using common::get_value;
using common::put_value;
namespace bus_note = mcore::bus_note;

namespace {

constexpr uint8_t kPinMask = (1u << EdgePort::kPins) - 1;
constexpr uint8_t kAssignmentMask = (1u << (2 * EdgePort::kPins)) - 1;

// The edges a pin's two bits select; neither is the low level.
constexpr unsigned kRising = 1;
constexpr unsigned kFalling = 2;

}  // namespace

EdgePort::EdgePort(uint8_t levels) : mcore::Device("eport"), inputs_(levels) {
}

void EdgePort::connect_irq(common::IrqSink& sink) {
    for (unsigned pin = 0; pin < kPins; pin++) {
        lines_[pin] = common::IrqLine(&sink, kFirstSource + int(pin));
    }
}

void EdgePort::reset() {
    assignment_ = 0;
    direction_ = 0;
    interrupt_enable_ = 0;
    data_ = 0;
    flags_ = 0;
    update_requests();
}

uint8_t EdgePort::pins() const {
    return uint8_t(((direction_ & data_) | (~direction_ & inputs_)) & kPinMask);
}

uint8_t EdgePort::requests() const {
    unsigned active = flags_;
    for (unsigned pin = 0; pin < kPins; pin++) {
        const bool low_level = ((assignment_ >> (2 * pin)) & 3) == 0;
        if (low_level && !(pins() & (1u << pin))) {
            active |= 1u << pin;
        }
    }
    return uint8_t(interrupt_enable_ & active);
}

void EdgePort::set_input(unsigned pin, bool level) {
    const uint8_t before = pins();
    const unsigned bit = 1u << pin;
    inputs_ = uint8_t((inputs_ & ~bit) | (level ? bit : 0));
    pins_changed(before);
}

void EdgePort::pins_changed(uint8_t before) {
    const uint8_t after = pins();
    for (unsigned pin = 0; pin < kPins; pin++) {
        const unsigned edges = unsigned(assignment_) >> (2 * pin);
        const unsigned bit = 1u << pin;
        const bool rose = (after & ~before & bit) != 0;
        const bool fell = (before & ~after & bit) != 0;
        if (((edges & kRising) && rose) || ((edges & kFalling) && fell)) {
            flags_ |= uint8_t(bit);
        }
    }
    update_requests();
}

void EdgePort::update_requests() {
    const uint8_t active = requests();
    for (unsigned pin = 0; pin < kPins; pin++) {
        lines_[pin].set((active & (1u << pin)) != 0, machine_ ? machine_->now() : 0);
    }
}

uint8_t EdgePort::read_byte(uint32_t offset) const {
    switch (Reg(offset)) {
        case Reg::AssignmentHigh: return 0;
        case Reg::AssignmentLow: return assignment_;
        case Reg::Direction: return direction_;
        case Reg::InterruptEnable: return interrupt_enable_;
        case Reg::Data: return data_;
        case Reg::Pins: return pins();
        case Reg::Flags: return flags_;
    }
    bus_note::beyond_registers();
    return 0;
}

void EdgePort::write_byte(uint32_t offset, uint8_t value) {
    if (offset > uint32_t(Reg::Flags)) {
        bus_note::beyond_registers();
        return;
    }
    const uint8_t before = pins();
    switch (Reg(offset)) {
        case Reg::AssignmentHigh: break;
        case Reg::Pins: return;
        case Reg::AssignmentLow: assignment_ = value & kAssignmentMask; break;
        case Reg::Direction: direction_ = value & kPinMask; break;
        case Reg::InterruptEnable: interrupt_enable_ = value & kPinMask; break;
        case Reg::Data: data_ = value & kPinMask; break;
        case Reg::Flags: flags_ &= uint8_t(~value); break;
    }
    pins_changed(before);
}

uint32_t EdgePort::read(uint32_t offset, unsigned size) {
    uint32_t value = 0;
    for (unsigned i = 0; i < size; i++) {
        value = (value << 8) | read_byte(offset + i);
    }
    return value;
}

void EdgePort::write(uint32_t offset, unsigned size, uint32_t value) {
    for (unsigned i = 0; i < size; i++) {
        write_byte(offset + i, uint8_t(value >> (8 * (size - 1 - i))));
    }
}

void EdgePort::save(std::vector<uint8_t>& out) const {
    put_value(out, assignment_);
    put_value(out, direction_);
    put_value(out, interrupt_enable_);
    put_value(out, data_);
    put_value(out, flags_);
    put_value(out, inputs_);
}

void EdgePort::load(const uint8_t*& in) {
    get_value(in, assignment_);
    get_value(in, direction_);
    get_value(in, interrupt_enable_);
    get_value(in, data_);
    get_value(in, flags_);
    get_value(in, inputs_);
}

}  // namespace sim::sc560002
