#include "mc9s12p/ports.h"

#include <optional>
#include <string_view>

#include "common/snapshot_io.h"
#include "hcs12/machine.h"

namespace sim::mc9s12p {

namespace {

constexpr uint16_t upper(uint16_t address) {
    return uint16_t(address - 0x240 + Ports::kUpper);
}

constexpr uint16_t kPucr = 0x0C;
constexpr uint16_t kEclkctl = 0x1C;
constexpr uint16_t kIrqcr = 0x1E;
constexpr uint8_t kNone = 0xFF;

// Where a port's registers are. `pull` has a bit a pin, or for A, B and E one for the port, in PUCR.
struct PortRegisters {
    uint8_t data;
    uint8_t input = kNone;  // PTI: the pin whatever the direction
    uint8_t direction;
    uint8_t pull;
    uint8_t polarity = kNone;  // a set bit pulls down (and makes a wake-up edge rising)
    uint8_t enable = kNone;    // key wake-up
    uint8_t flags = kNone;
    uint8_t pucr_bit = 0;
    uint8_t mask = 0xFF;  // the pins there are
};

constexpr PortRegisters group(uint16_t base, uint8_t mask, bool wakes) {
    const auto at = [base](uint16_t k) { return uint8_t(upper(uint16_t(base + k))); };
    return {.data = at(0), .input = at(1), .direction = at(2), .pull = at(4), .polarity = at(5),
            .enable = wakes ? at(6) : kNone, .flags = wakes ? at(7) : kNone, .mask = mask};
}
constexpr PortRegisters shared_pull(uint8_t data, uint8_t direction, uint8_t pucr_bit) {
    return {.data = data, .direction = direction, .pull = uint8_t(kPucr), .pucr_bit = pucr_bit};
}

constexpr std::array<PortRegisters, kPorts> kPortTable{
    shared_pull(0x00, 0x02, 0x01),    // A
    shared_pull(0x01, 0x03, 0x02),    // B
    shared_pull(0x08, 0x09, 0x10),    // E
    group(0x240, 0xFF, false),        // T
    group(0x248, 0xFF, false),        // S
    group(0x250, 0xFF, false),        // M
    group(0x258, 0xFF, true),         // P
    group(0x268, 0xC7, true),         // J
    PortRegisters{.data = uint8_t(upper(0x270)), .direction = uint8_t(upper(0x272)), .pull = uint8_t(upper(0x276)), .mask = 0x03},
    PortRegisters{.data = uint8_t(upper(0x271)), .direction = uint8_t(upper(0x273)), .pull = uint8_t(upper(0x277))},
};

constexpr const PortRegisters& registers_of(Port port) {
    return kPortTable[size_t(port)];
}

std::optional<Port> port_with(uint8_t PortRegisters::*which, uint16_t offset) {
    for (size_t k = 0; k < kPorts; k++) {
        if (kPortTable[k].*which == offset) {
            return Port(k);
        }
    }
    return std::nullopt;
}

constexpr hcs12::DeviceRegister kNames[] = {
    {"PORTA", 0x00}, {"PORTB", 0x01}, {"DDRA", 0x02}, {"DDRB", 0x03}, {"PORTE", 0x08}, {"DDRE", 0x09}, {"PUCR", kPucr}, {"IRQCR", kIrqcr},
    {"PTT", upper(0x240)}, {"DDRT", upper(0x242)}, {"PTS", upper(0x248)}, {"DDRS", upper(0x24A)},
    {"PTM", upper(0x250)}, {"DDRM", upper(0x252)}, {"PTP", upper(0x258)}, {"DDRP", upper(0x25A)},
    {"PTJ", upper(0x268)}, {"DDRJ", upper(0x26A)}, {"PT1AD0", upper(0x271)}, {"DDR1AD0", upper(0x273)}};

}  // namespace

std::span<const hcs12::DeviceRegister> Ports::registers() const {
    return kNames;
}

uint8_t Ports::outputs(Port port) const {
    const PortRegisters& r = registers_of(port);
    return regs_[r.direction] & r.mask;
}

uint8_t Ports::pins(Port port) const {
    const PortRegisters& r = registers_of(port);
    const uint8_t out = outputs(port);
    const uint8_t driven = driven_[size_t(port)];
    uint8_t pulled_up = r.pucr_bit != 0 ? ((regs_[kPucr] & r.pucr_bit) != 0 ? uint8_t{0xFF} : uint8_t{0}) : regs_[r.pull];
    if (r.polarity != kNone) {
        pulled_up = uint8_t(pulled_up & ~regs_[r.polarity]);
    }
    const uint8_t outside = uint8_t((levels_[size_t(port)] & driven) | (pulled_up & ~driven));
    return uint8_t(((regs_[r.data] & out) | (outside & ~out)) & r.mask);
}

void Ports::pins_changed(Port port, uint8_t before) {
    const PortRegisters& r = registers_of(port);
    if (r.flags != kNone) {
        const uint8_t now = pins(port);
        const uint8_t rising = regs_[r.polarity];
        regs_[r.flags] |= uint8_t(((~before & now & rising) | (before & ~now & ~rising)) & r.mask);
        update_irqs();
    }
}

void Ports::drive(Port port, int pin, bool level) {
    const uint8_t before = pins(port);
    const uint8_t bit = uint8_t(1u << pin);
    uint8_t& levels = levels_[size_t(port)];
    driven_[size_t(port)] |= bit;
    levels = uint8_t(level ? levels | bit : levels & ~bit);
    pins_changed(port, before);
}

void Ports::release(Port port, int pin) {
    const uint8_t before = pins(port);
    driven_[size_t(port)] &= uint8_t(~(1u << pin));
    pins_changed(port, before);
}

void Ports::update_irqs() {
    const uint64_t now = m->now();
    const auto on = [this](Port port) {
        const PortRegisters& r = registers_of(port);
        return (regs_[r.flags] & regs_[r.enable]) != 0;
    };
    port_j_irq.set(on(Port::J), now);
    port_p_irq.set(on(Port::P), now);
}

void Ports::reset() {
    regs_.fill(0);
    regs_[kPucr] = 0x50;
    regs_[kEclkctl] = 0xC0;
    regs_[kIrqcr] = 0x40;
    regs_[upper(0x24C)] = 0x0F;  // PERS
    regs_[upper(0x26C)] = 0xC7;  // PERJ
    update_irqs();
}

uint8_t Ports::read(uint16_t offset) {
    if (const auto port = port_with(&PortRegisters::data, offset)) {
        // the latch of an output, the pin of an input
        const uint8_t out = outputs(*port);
        return uint8_t((regs_[offset] & out) | (pins(*port) & ~out));
    }
    if (const auto port = port_with(&PortRegisters::input, offset)) {
        return pins(*port);
    }
    return offset < regs_.size() ? regs_[offset] : uint8_t{0};
}

void Ports::write(uint16_t offset, uint8_t value) {
    if (offset >= regs_.size() || port_with(&PortRegisters::input, offset)) {
        return;
    }
    if (port_with(&PortRegisters::flags, offset)) {
        regs_[offset] = uint8_t(regs_[offset] & ~value);
        update_irqs();
        return;
    }
    // (a pin the part drives itself, or whose pull changes, can make a wake-up edge)
    const uint8_t port_j = pins(Port::J);
    const uint8_t port_p = pins(Port::P);
    regs_[offset] = value;
    pins_changed(Port::J, port_j);
    pins_changed(Port::P, port_p);
}

void Ports::save(std::vector<uint8_t>& out) const {
    common::put_value(out, regs_);
    common::put_value(out, driven_);
    common::put_value(out, levels_);
}

void Ports::load(const uint8_t*& in) {
    common::get_value(in, regs_);
    common::get_value(in, driven_);
    common::get_value(in, levels_);
}

}  // namespace sim::mc9s12p
