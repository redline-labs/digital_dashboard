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

void Ports::set_quiet_bits(size_t port) {
    const auto latch = uint16_t(pin_register(port) + 2);
    const uint8_t outputs = reg(uint16_t(latch - 1));  // an input's PORT bit is its pull-up: PIN may not follow it
    auto& quiet = m().core().quiet_bits;
    quiet[0][latch] = uint8_t(outputs & ~listened_[port].falling);
    quiet[1][latch] = uint8_t(outputs & ~listened_[port].rising);
}

void Ports::listen(Port port, uint8_t rising, uint8_t falling) {
    listened_[size_t(port)] = {rising, falling};
    set_quiet_bits(size_t(port));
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

uint8_t Ports::outputs(Port port) const {
    return reg(uint16_t(pin_register(size_t(port)) + 1));
}

bool Ports::is_output(Pin pin) const {
    return ((outputs(pin.port) >> pin.bit) & 1) != 0;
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
    const bool direction = address == uint16_t(pin + 1);
    if (direction) {
        set_quiet_bits(port);
    }
    const Edges& edges = listened_[port];
    const bool heard = ((~before & after & edges.rising) | (before & ~after & edges.falling)) != 0;
    // a pin that becomes an output at the level it had is news to the board too
    if ((heard || direction) && on_output) {
        on_output(Port(port), before, after, m().now());
    }
}

void Ports::write_bit(uint16_t address, uint8_t bit, bool set) {
    const auto mask = uint8_t(1u << bit);
    const auto port = size_t(address - reg::PINB) / 3;
    const uint16_t pin = pin_register(port);
    if (address == pin) {
        write(address, set ? mask : uint8_t{0});
        return;
    }
    const uint8_t old = reg(address);
    if (address == pin + 2 && (reg(uint16_t(pin + 1)) & mask) != 0) {
        // the usual case, a clock being toggled: an output, which is where its PORT bit is
        if (((old & mask) != 0) == set) {
            return;
        }
        reg(address) = uint8_t(old ^ mask);
        const uint8_t before = reg(pin);
        reg(pin) = uint8_t(before ^ mask);
        const Edges& edges = listened_[port];
        if (((set ? edges.rising : edges.falling) & mask) != 0 && on_output) {
            on_output(Port(port), before, uint8_t(before ^ mask), m().now());
        }
        return;
    }
    write(address, uint8_t(set ? old | mask : old & ~mask));
}

void Ports::refresh() {
    for (size_t p = 0; p < outside_.size(); p++) {
        update(p);
        set_quiet_bits(p);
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
    for (size_t p = 0; p < outside_.size(); p++) {
        set_quiet_bits(p);
    }
}

}  // namespace sim::atmega32c1
