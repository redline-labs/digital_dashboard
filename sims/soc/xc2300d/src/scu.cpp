#include "xc2300d/scu.h"

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "xc2300d/layout.h"

namespace sim::xc2300d {

namespace {
using namespace layout::scu;
constexpr uint16_t kAck = 0x8000;

model_gap::Once<1> watchdog_gap;
model_gap::Once<1> loader_gap;
}  // namespace

Scu::Scu() : Device("soc.scu") {
}

void Scu::attach(c166::Machine& machine) {
    Device::attach(machine);
    machine.on_diswdt = [this] { s_.watchdog = false; };
    machine.on_srvwdt = [] {};
    machine.on_einit = [this] {
        if (s_.watchdog) {
            model_gap::warn(watchdog_gap, "xc2300d: the watchdog is left enabled, and does not count here");
        }
    };
}

void Scu::reset() {
    const State before = s_;
    s_ = State{};
    static_assert(kClock.size() == std::tuple_size_v<decltype(State::clock)>);
    for (const ResetValue& r : kStorage) {
        set_reg(r.address, r.value);
    }
    for (const ResetValue& r : kClock) {
        set_reg(r.address, r.value);
    }
    if (before.by_software) {  // an application reset leaves the clocks as they were
        set_reg(kRststat0, 0xC000);
        set_reg(kStmem0, 0);
        s_.findis = before.findis;
        for (size_t i = 0; i < kClock.size(); i++) {
            set_reg(kClock[i].address, before.clock[i]);
        }
    }
}

uint16_t Scu::pll_status() const {
    const uint16_t con0 = reg(kPllcon0);
    const uint16_t con1 = reg(kPllcon1);
    const bool vco_on = (con0 & 0x0002) == 0 && (con1 & 0x0001) == 0;
    const bool bypassed = (con0 & 0x0001) != 0;
    unsigned out = 0xD000;  // oscillator locked and stable, regulator on
    out |= !bypassed && vco_on ? 1u : 0u;
    out |= (con1 & 0x0001) != 0 ? 1u << 1 : 0u;
    out |= (con1 & 0x0002) != 0 ? 1u << 2 : 0u;
    out |= vco_on ? 1u << 3 : 0u;
    // a divider is ready once its acknowledge bit is set
    out |= (con1 & kAck) != 0 ? 1u << 5 : 0u;
    out |= (con0 & kAck) != 0 ? 1u << 6 : 0u;
    out |= (reg(kPllcon2) & kAck) != 0 ? 1u << 7 : 0u;
    out |= (reg(kPllcon3) & kAck) != 0 ? 1u << 8 : 0u;
    out |= s_.findis ? 1u << 9 : 0u;
    return uint16_t(out);
}

uint16_t Scu::read(uint32_t address) {
    return address == kPllstat ? pll_status() : reg(address);
}

uint16_t Scu::peek(uint32_t address) {
    return read(address);
}

// The command sequence AAAA, 5554, 96 and the inverted password, then the new level and password. Any other command is one
// word, 8E and the inverted password.
void Scu::write_security(uint16_t value) {
    const uint16_t status = reg(kSls);
    const auto inverted = uint8_t(~status);
    if (value == 0xAAAA) {
        s_.command = 1;
    } else if (value == 0x5554 && s_.command == 1) {
        s_.command = 2;
    } else if ((value >> 8) == 0x96 && uint8_t(value) == inverted && s_.command == 2) {
        s_.command = 3;
    } else {
        if (s_.command == 3) {
            set_reg(kSls, value & 0x18FF);
        }
        s_.command = 0;
    }
}

void Scu::write(uint32_t address, uint16_t value, uint16_t mask) {
    (void)mask;  // an ESFR: a byte write clears the other byte
    switch (address) {
        case kSwrstcon:
            set_reg(address, value & 0xFF01);
            if ((value & 0x0002) != 0) {  // SWRSTREQ
                s_.by_software = true;
                // SWBOOT: start as SWCFG says (UM table 11-2), of which bits 1:0 are 10 for the flash
                if ((value & 0x0001) != 0 && (value >> 8 & 3) != 2) {
                    model_gap::warn(loader_gap,
                                    "xc2300d: a restart into the ROM's bootstrap loader (SWRSTCON = {:04X}); it starts from flash", value);
                }
                for (size_t i = 0; i < kClock.size(); i++) {  // the registers are cleared before reset() runs
                    s_.clock[i] = reg(kClock[i].address);
                }
                software_resets_++;
                m().request_reset();
            }
            return;
        case kSlc:
            write_security(value);
            return;
        case kStatclr1:
            if ((value & 0x0010) != 0) {
                s_.findis = true;
            }
            if ((value & 0x0020) != 0) {
                s_.findis = false;
            }
            return;
        case kHposccon:
            set_reg(address, uint16_t((value & ~0x1800) | 0x0001));
            return;
        default:
            return;  // PLLSTAT and SLS are read only
    }
}

void Scu::save(std::vector<uint8_t>& out) const {
    common::put_value(out, s_);
}

void Scu::load(const uint8_t*& in) {
    common::get_value(in, s_);
}

}  // namespace sim::xc2300d
