#include "xc2300d/scu.h"

#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::xc2300d {

namespace {
constexpr uint16_t kSwrstcon = 0xF0AE, kRststat0 = 0xF0B2, kPllstat = 0xF0BC, kSlc = 0xF0C0, kSls = 0xF0C2, kStatclr1 = 0xF0E2,
                   kHposccon = 0xF1B4, kPllcon0 = 0xF1B8, kPllcon1 = 0xF1BA, kPllcon2 = 0xF1BC, kPllcon3 = 0xF1BE;
constexpr uint16_t kSyscon0 = 0xFF4A, kStmem0 = 0xF0A0;
constexpr uint16_t kAck = 0x8000;

struct ResetValue {
    uint16_t address;
    uint16_t value;
};
// Registers that only have to read as written, and what they hold when the boot ROM jumps to the flash after power-on (the
// manual's table 11-5 over the reset values).
constexpr auto kStorage = std::to_array<ResetValue>({
    {0xF030, 0}, {0xF032, 0}, {0xF034, 0}, {0xF036, 0},                   // external request unit inputs
    {0xF078, 0x1313}, {0xF07A, 0x3028}, {0xF07C, 0x2801}, {0xF07E, 0x1820},  // IDPROG, IDMEM, IDCHIP, IDMANUF
    {0xF080, 0x0941}, {0xF082, 0}, {0xF084, 0x0100}, {0xF086, 0x0101}, {0xF094, 0x00DB}, {0xF096, 0x001B},
    {0xF0A0, 0x0010}, {0xF0B0, 0xFFFF}, {0xF0B2, 0}, {0xF0B4, 0xF000}, {0xF0B6, 0}, {0xF0B8, 0}, {0xF0BA, 0x0002},
    {0xF0C4, 0}, {0xF0DA, 0}, {0xF0DC, 0x000F}, {0xF0E0, 0}, {0xF0E4, 0}, {0xF0E6, 0},
    {0xF100, 0x000E}, {0xF102, 0x0002}, {0xF104, 0x0002}, {0xF1A0, 0}, {0xF1A8, 0}, {0xF1AA, 0}, {0xF1AE, 0}, {0xF1B0, 0},
    {0xF1B2, 0x0A0A}, {0xF1B6, 0}, {0xF1E0, 0x8000}, {0xF1E4, 0x2544},
    {0xFE1E, 0},  // MultiCAN's KSCCFG
    {0xFE80, 0}, {0xFE82, 0}, {0xFE84, 0}, {0xFE86, 0x4444}, {0xFE88, 0x1111}, {0xFE8C, 0}, {0xFE8E, 0}, {0xFE90, 0x009F},
    {0xFE92, 0x8254}, {0xFE96, 0}, {0xFE98, 0}, {0xFED0, 0}, {0xFED2, 0}, {0xFF00, 0}, {0xFF02, 0}, {0xFF04, 0}, {0xFF2E, 0},
});

constexpr auto kClock = std::to_array<ResetValue>({
    {kHposccon, 0x053D},  // PLLV: the external clock is there
    {kPllcon0, 0x0F00}, {kPllcon1, 0x000A}, {kPllcon2, 0x0001}, {kPllcon3, 0x0007},
    {kSyscon0, 0x0002},
});

model_gap::Once<1> watchdog_gap;
model_gap::Once<1> loader_gap;
}  // namespace

Scu::Scu() : Device("soc.scu") {
}

void Scu::attach(c166::Machine& machine) {
    using c166::Access;
    Device::attach(machine);
    for (const ResetValue& r : kStorage) {
        machine.claim_storage(r.address, r.address);
    }
    machine.claim_storage(kSyscon0, kSyscon0);
    machine.claim(kSwrstcon, kSwrstcon, *this, Access::Plain, Access::Device);
    machine.claim(kPllstat, kPllstat, *this, Access::Device, Access::Device);
    machine.claim(kSlc, kSls, *this, Access::Plain, Access::Device);
    machine.claim(kStatclr1, kStatclr1, *this, Access::Plain, Access::Device);
    machine.claim(kHposccon, kHposccon, *this, Access::Plain, Access::Device);
    machine.claim(kPllcon0, kPllcon3, *this, Access::Plain, Access::Plain);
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
