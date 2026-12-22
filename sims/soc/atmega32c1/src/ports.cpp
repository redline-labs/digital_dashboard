#include "atmega32c1/ports.h"

#include "atmega32c1/registers.h"
#include "common/snapshot_io.h"

namespace sim::atmega32c1 {

namespace {
constexpr uint8_t kPud = 0x10;  // MCUCR

constexpr uint16_t pin_register(size_t port) {
    return uint16_t(reg::PINB + 3 * port);
}
}  // namespace

void Ports::attach(avr::Machine& machine) {
    Device::attach(machine);
    using avr::Access;
    for (size_t p = 0; p < outside_.size(); p++) {
        const uint16_t pin = pin_register(p);
        machine.claim(pin, *this, Access::Plain, Access::Device);  // PIN is kept current by update()
        machine.claim(uint16_t(pin + 1), *this, Access::Plain, Access::Device);
        machine.claim(uint16_t(pin + 2), *this, Access::Plain, Access::Device);
    }
}

uint8_t Ports::levels(size_t port) const {
    const uint8_t ddr = reg(uint16_t(pin_register(port) + 1));
    const uint8_t latch = reg(uint16_t(pin_register(port) + 2));
    const Outside& o = outside_[port];
    const uint8_t pulled = (reg(reg::MCUCR) & kPud) ? uint8_t{0} : latch;
    const auto input = uint8_t((o.driven & o.level) | (~o.driven & pulled));
    return uint8_t((ddr & latch) | (~ddr & input));
}

void Ports::update(size_t port) {
    reg(pin_register(port)) = levels(port);
}

void Ports::drive(Pin pin, std::optional<bool> level) {
    Outside& o = outside_[size_t(pin.port)];
    const auto mask = uint8_t(1u << pin.bit);
    o.driven = uint8_t(level ? o.driven | mask : o.driven & ~mask);
    o.level = uint8_t(level.value_or(false) ? o.level | mask : o.level & ~mask);
    update(size_t(pin.port));
}

bool Ports::level(Pin pin) const {
    return ((levels(size_t(pin.port)) >> pin.bit) & 1) != 0;
}

bool Ports::is_output(Pin pin) const {
    return ((reg(uint16_t(pin_register(size_t(pin.port)) + 1)) >> pin.bit) & 1) != 0;
}

void Ports::write(uint16_t address, uint8_t value) {
    const auto port = size_t(address - reg::PINB) / 3;
    const uint16_t pin = pin_register(port);
    const uint8_t before = reg(pin);
    if (address == pin) {
        reg(uint16_t(pin + 2)) ^= value;  // a one written to PIN toggles PORT
    } else {
        reg(address) = value;
    }
    const uint8_t after = levels(port);
    reg(pin) = after;
    // a pin that becomes an output at the level it had is news to the board too
    if ((before != after || address == uint16_t(pin + 1)) && on_output) {
        on_output(Port(port), before, after, m().now());
    }
}

void Ports::write_bit(uint16_t address, uint8_t bit, bool set) {
    const auto mask = uint8_t(1u << bit);
    if ((address - reg::PINB) % 3 == 0) {
        write(address, set ? mask : uint8_t{0});
        return;
    }
    const uint8_t old = reg(address);
    write(address, uint8_t(set ? old | mask : old & ~mask));
}

void Ports::refresh() {
    for (size_t p = 0; p < outside_.size(); p++) {
        update(p);
    }
}

void Ports::reset() {
    refresh();
}

void Ports::save(std::vector<uint8_t>& out) const {
    common::put_value(out, outside_);
}

void Ports::load(const uint8_t*& in) {
    common::get_value(in, outside_);
}

}  // namespace sim::atmega32c1
