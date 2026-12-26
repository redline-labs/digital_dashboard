#include "xc2300d/ports.h"

#include <span>

#include "common/snapshot_io.h"
#include "xc2300d/layout.h"

namespace sim::xc2300d {

namespace {
using namespace layout::ports;
}  // namespace

Ports::Ports() : Device("soc.ports") {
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
