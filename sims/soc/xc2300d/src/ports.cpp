#include "xc2300d/ports.h"

#include <span>

#include "common/snapshot_io.h"

namespace sim::xc2300d {

namespace {

struct Layout {
    uint8_t number;
    uint8_t pins;
    bool outputs;  // P5 is input only
};
constexpr auto kPorts = std::to_array<Layout>({{2, 14, true}, {5, 16, false}, {6, 4, true}, {10, 16, true}});

constexpr uint32_t out_register(size_t n) {
    return uint32_t(0xFFA2 + 2 * n);
}
constexpr uint32_t in_register(size_t n) {
    return uint32_t(0xFF80 + 2 * n);
}
constexpr uint32_t omr_register(size_t n) {
    return uint32_t(0xE9C0 + 4 * n);
}
constexpr uint32_t iocr_register(size_t n) {
    return uint32_t(0xE800 + 0x20 * n);
}
constexpr uint32_t pocon_register(size_t n) {
    return uint32_t(0xE8A0 + 2 * n);
}
constexpr uint16_t kP2Didis = 0xE9FE, kP5Didis = 0xFE8A, kP6Didis = 0xFE4E;
static_assert(out_register(2) == 0xFFA6 && out_register(10) == 0xFFB6 && in_register(2) == 0xFF84);
static_assert(iocr_register(10) == 0xE940 && omr_register(10) == 0xE9E8 && pocon_register(6) == 0xE8AC);

}  // namespace

Ports::Ports() : Device("soc.ports") {
}

void Ports::attach(c166::Machine& machine) {
    using c166::Access;
    Device::attach(machine);
    for (const Layout& p : kPorts) {
        const size_t n = p.number;
        machine.claim(in_register(n), in_register(n), *this, Access::Plain, Access::Device);
        if (p.outputs) {
            machine.claim(out_register(n), out_register(n), *this, Access::Plain, Access::Device);
            machine.claim(omr_register(n), omr_register(n) + 2, *this, Access::Plain, Access::Device);
            machine.claim(iocr_register(n), iocr_register(n) + 2 * (p.pins - 1u), *this, Access::Plain, Access::Device);
            machine.claim_storage(pocon_register(n), pocon_register(n));
        }
    }
    machine.claim_storage(kP2Didis, kP2Didis);
    machine.claim_storage(kP5Didis, kP5Didis);
    machine.claim_storage(kP6Didis, kP6Didis);
}

void Ports::reset() {
    for (const Layout& p : kPorts) {
        refresh(p.number);
    }
}

uint16_t Ports::pins(Port port) const {
    return reg(in_register(size_t(port)));
}

uint16_t Ports::driven(Port port) const {
    const auto n = size_t(port);
    unsigned out = 0;
    for (const Layout& p : kPorts) {
        if (p.number != n || !p.outputs) {
            continue;
        }
        for (unsigned pin = 0; pin < p.pins; pin++) {
            // PC (bits 7 to 4): 1x00 is general purpose output, push-pull or open drain
            if ((reg(iocr_register(n) + 2 * pin) & 0xB0) == 0x80) {
                out |= 1u << pin;
            }
        }
    }
    return uint16_t(out);
}

void Ports::refresh(size_t n) {
    const uint16_t before = reg(in_register(n));
    const uint16_t outputs = driven(Port(n));
    const uint16_t out = outputs == 0 ? uint16_t{0} : reg(out_register(n));
    const auto after = uint16_t((external_[n] & ~outputs) | (out & outputs));
    if (after != before) {
        set_reg(in_register(n), after);
        if (on_pins) {
            on_pins(Port(n), before, after);
        }
    }
}

void Ports::set_input(Port port, uint16_t mask, uint16_t levels) {
    const auto n = size_t(port);
    external_[n] = uint16_t((external_[n] & ~mask) | (levels & mask));
    refresh(n);
}

void Ports::write(uint32_t address, uint16_t value, uint16_t mask) {
    for (const Layout& p : kPorts) {
        const size_t n = p.number;
        if (!p.outputs) {
            continue;
        }
        if (address == out_register(n)) {
            set_reg(address, value);
            refresh(n);
            return;
        }
        if (address - iocr_register(n) < 2u * p.pins) {
            set_reg(address, merged(address, value, mask));
            refresh(n);
            return;
        }
        if (address - omr_register(n) < 4) {
            // low byte: set; high byte: clear; both: toggle. OMRH is for pins 8 to 15.
            const unsigned shift = address == omr_register(n) ? 0 : 8;
            const auto set = uint16_t((value & 0xFF) << shift);
            const auto clear = uint16_t((value >> 8) << shift);
            const uint16_t old = reg(out_register(n));
            const auto toggled = uint16_t(old ^ (set & clear));
            set_reg(out_register(n), uint16_t((toggled | (set & ~clear)) & ~(clear & ~set)));
            refresh(n);
            return;
        }
    }
}

void Ports::save(std::vector<uint8_t>& out) const {
    common::put_value(out, external_);
}

void Ports::load(const uint8_t*& in) {
    common::get_value(in, external_);
}

}  // namespace sim::xc2300d
