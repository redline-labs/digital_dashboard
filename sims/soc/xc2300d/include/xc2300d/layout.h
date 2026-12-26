// Each peripheral's registers -- from its base if the part has several of it, else by address -- and how the CPU's accesses reach them (user's manual V1.1). The peripherals
// use the addresses; map.h places them.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "c166/core.h"
#include "xc2300d/registers.h"

namespace sim::xc2300d::layout {

using c166::Access;
using c166::RegisterRange;

namespace gpt {
inline constexpr uint32_t kKsccfg = 0xFE1C, kCount = 0xFE40, kT5 = 0xFE46, kCaprel = 0xFE4A, kPisel = 0xFE4C, kControl = 0xFF40,
                   kT5con = 0xFF46, kT6con = 0xFF48;
inline constexpr auto kRegisters = std::to_array<RegisterRange>({
    {kKsccfg, kKsccfg},
    {kCount, kCount + 4, Access::Device, Access::Device},
    {kT5, kCaprel},
    {kPisel, kPisel},
    {kControl, kControl + 4, Access::Plain, Access::Device},
    {kT5con, kT6con, Access::Plain, Access::Device},
});
}  // namespace gpt

namespace capcom2 {
inline constexpr uint32_t kCount = 0xF050, kReload = 0xF054, kIoc = 0xF066, kKsccfg = 0xFE24, kSem = 0xFE28, kSee = 0xFE2A,
                   kChannel = 0xFE60, kTcon = 0xFF20, kMode = 0xFF22, kDrm = 0xFF2A, kOut = 0xFF2C;
inline constexpr auto kRegisters = std::to_array<RegisterRange>({
    {kCount, kCount + 2, Access::Device, Access::Device},
    {kReload, kReload + 2},
    {kIoc, kIoc, Access::Plain, Access::Device},
    {kKsccfg, kKsccfg},
    {kSem, kSee},
    {kChannel, kChannel + 30},
    {kTcon, kTcon, Access::Plain, Access::Device},
    {kMode, kMode + 6, Access::Plain, Access::Device},
    {kDrm, kOut},
});
}  // namespace capcom2

namespace adc {
inline constexpr uint32_t kB = kAdcBase;
inline constexpr uint32_t kGlobctr = kB + 0x10, kGlobstr = kB + 0x12, kAsenr = kB + 0x18, kChctr = kB + 0x20, kResr = kB + 0x40,
                   kVfr = kB + 0x80, kRssr = kB + 0x82, kEvinfr = kB + 0xA0, kEvincr = kB + 0xA2, kEvinpr0 = kB + 0xA8,
                   kEvinpr8 = kB + 0xAC, kEvinpr12 = kB + 0xAE, kRcr = kB + 0xB0, kInpcr = kB + 0xC0, kQueue0 = kB + 0xE0,
                   kCrcr1 = kB + 0xE8, kCrpr1 = kB + 0xEA, kCrmr1 = kB + 0xEC, kQueue2 = kB + 0xF0, kChctrHigh = kB + 0x220,
                   kCrcr1e = kB + 0x214, kCrpr1e = kB + 0x216;
inline constexpr auto kRegisters = std::to_array<RegisterRange>({
    {kB, kB + 0x0E},  // trigger inputs, KSCFG, ID
    {kGlobctr, kGlobctr},
    {kGlobstr, kGlobstr, Access::Device, Access::Device},
    {kB + 0x14, kAsenr},
    {kChctr, kChctr + 30},
    {kResr, kResr + 0x3E, Access::Device, Access::Device},
    {kVfr, kVfr, Access::Device, Access::Device},
    {kRssr, kRssr, Access::Plain, Access::Device},
    {kB + 0x84, kB + 0x8A},  // limits
    {kB + 0x90, kB + 0x9E},  // channel events
    {kEvinfr, kEvincr, Access::Plain, Access::Device},
    {kEvinpr0, kEvinpr12},
    {kRcr, kRcr + 14, Access::Device, Access::Device},
    {kInpcr, kInpcr + 2},
    {kB + 0xC8, kB + 0xDE},
    {kQueue0, kQueue0 + 6, Access::Plain, Access::Device},
    {kCrcr1, kCrmr1, Access::Device, Access::Device},
    {kQueue2, kQueue2 + 6, Access::Plain, Access::Device},
    {kB + 0x200, kB + 0x20A},
    {kCrcr1e, kCrpr1e, Access::Device, Access::Device},
    {kChctrHigh, kChctrHigh + 10},
});
}  // namespace adc

namespace usic {
// a channel
inline constexpr uint32_t kFdrl = 0x04, kKscfg = 0x0C, kCcr = 0x10, kInprl = 0x14, kInprh = 0x16, kBrgl = 0x1C, kBrgh = 0x1E,
                   kDx0cr = 0x20, kDx2cr = 0x28, kSctrl = 0x30, kSctrh = 0x32, kFmrl = 0x38, kFmrh = 0x3A, kTcsrl = 0x3C,
                   kTcsrh = 0x3E, kPcrl = 0x40, kPcrh = 0x42, kPsr = 0x44, kPscr = 0x48, kRbufd = 0x4C, kRbuf0 = 0x50,
                   kRbufsr = 0x58, kRbuf = 0x5C, kRbuf01srl = 0x60, kTbuf = 0x80, kTbufEnd = 0xFE, kFifo = 0x100,
                   kFifoEnd = 0x126;
inline constexpr auto kRegisters = std::to_array<RegisterRange>({
    {kFdrl, kFdrl + 2},
    {0x08, 0x0A},  // the module's ID
    {kKscfg, kKscfg},
    {kCcr, kCcr, Access::Plain, Access::Device},
    {kInprl, kInprh},
    {0x18, 0x18},  // CCFG
    {kBrgl, kBrgh},
    {kDx0cr, kDx0cr},
    {kDx0cr + 4, kDx0cr + 4},
    {kDx2cr, kDx2cr},
    {kSctrl, kSctrh},
    {kFmrl, kFmrh, Access::Plain, Access::Device},
    {kTcsrl, kTcsrh, Access::Plain, Access::Device},
    {kPcrl, kPcrh},
    {kPsr, kPsr, Access::Plain, Access::Device},
    {kPscr, kPscr, Access::Plain, Access::Device},
    {kRbufd, kRbufd, Access::Plain, Access::Device},
    {kRbuf0, kRbuf0, Access::Plain, Access::Device},
    {kRbuf0 + 4, kRbuf0 + 4, Access::Plain, Access::Device},
    {kRbufsr, kRbufsr, Access::Plain, Access::Device},
    {kRbuf, kRbuf, Access::Device, Access::Device},
    {kRbuf01srl, kRbuf01srl + 2, Access::Plain, Access::Device},
    {kTbuf, kTbufEnd, Access::Plain, Access::Device},
    {kFifo, kFifoEnd, Access::Plain, Access::Device},
});
}  // namespace usic

namespace ccu6 {
inline constexpr uint32_t kKscfg = 0x00, kPisell = 0x04, kId = 0x08, kKscsr = 0x0E, kT12 = 0x10, kT12pr = 0x12,
                   kT12dtc = 0x14, kCc60r = 0x18, kCc62r = 0x1C, kCc60sr = 0x20, kCc62sr = 0x24, kTctr4 = 0x26, kCmpstat = 0x28,
                   kCmpmodif = 0x2A, kTctr0 = 0x2C, kTctr2 = 0x2E, kT13 = 0x30, kT13pr = 0x32, kCc63r = 0x34, kCc63sr = 0x36,
                   kModctr = 0x40, kT12msel = 0x46, kMcmouts = 0x4A, kMcmctr = 0x4E, kIs = 0x50, kIss = 0x52, kIsr = 0x54,
                   kInp = 0x56, kIen = 0x58;
inline constexpr auto kRegisters = std::to_array<RegisterRange>({
    {kKscfg, kKscfg},
    {kPisell, kId},
    {kKscsr, kKscsr},
    {kT12, kT12, Access::Device, Access::Device},
    {kT12pr, kT12pr, Access::Device, Access::Device},
    {kT12dtc, kT12dtc},
    {kCc60r, kCc62r, Access::Device, Access::Device},
    {kCc60sr, kCc62sr, Access::Plain, Access::Device},
    {kTctr4, kTctr4, Access::Plain, Access::Device},
    {kCmpstat, kCmpstat, Access::Device, Access::Device},
    {kCmpmodif, kCmpmodif, Access::Plain, Access::Device},
    {kTctr0, kTctr0, Access::Device, Access::Device},
    {kTctr2, kTctr2, Access::Plain, Access::Device},
    {kT13, kT13pr, Access::Device, Access::Device},
    {kCc63r, kCc63r, Access::Device, Access::Device},
    {kCc63sr, kCc63sr, Access::Plain, Access::Device},
    {kModctr, kModctr + 4},
    {kT12msel, kT12msel, Access::Plain, Access::Device},
    {kMcmouts, kMcmctr},
    {kIs, kIs, Access::Device, Access::Device},
    {kIss, kIsr, Access::Plain, Access::Device},
    {kInp, kInp},
    {kIen, kIen, Access::Plain, Access::Device},
});
}  // namespace ccu6

namespace scu {
inline constexpr uint16_t kSwrstcon = 0xF0AE, kRststat0 = 0xF0B2, kPllstat = 0xF0BC, kSlc = 0xF0C0, kSls = 0xF0C2, kStatclr1 = 0xF0E2,
                   kHposccon = 0xF1B4, kPllcon0 = 0xF1B8, kPllcon1 = 0xF1BA, kPllcon2 = 0xF1BC, kPllcon3 = 0xF1BE;
inline constexpr uint16_t kSyscon0 = 0xFF4A, kStmem0 = 0xF0A0;

struct ResetValue {
    uint16_t address;
    uint16_t value;
};
// Registers that only have to read as written, and what they hold when the boot ROM jumps to the flash after power-on (the
// manual's table 11-5 over the reset values).
inline constexpr auto kStorage = std::to_array<ResetValue>({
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

inline constexpr auto kClock = std::to_array<ResetValue>({
    {kHposccon, 0x053D},  // PLLV: the external clock is there
    {kPllcon0, 0x0F00}, {kPllcon1, 0x000A}, {kPllcon2, 0x0001}, {kPllcon3, 0x0007},
    {kSyscon0, 0x0002},
});

// the storage above, and the registers that do something
inline constexpr auto kRegisters = [] {
    constexpr auto kActive = std::to_array<RegisterRange>({
        {kSyscon0, kSyscon0},
        {kSwrstcon, kSwrstcon, Access::Plain, Access::Device},
        {kPllstat, kPllstat, Access::Device, Access::Device},
        {kSlc, kSls, Access::Plain, Access::Device},
        {kStatclr1, kStatclr1, Access::Plain, Access::Device},
        {kHposccon, kHposccon, Access::Plain, Access::Device},
        {kPllcon0, kPllcon3},
    });
    std::array<RegisterRange, kStorage.size() + kActive.size()> out{};
    std::ranges::copy(kActive, std::ranges::transform(kStorage, out.begin(), [](const ResetValue& r) {
                                   return RegisterRange{r.address, r.address};
                               }).out);
    return out;
}();
}  // namespace scu

namespace ports {
struct Layout {
    uint8_t number;
    uint8_t pins;
    bool outputs;  // P5 is input only
};
inline constexpr auto kPorts = std::to_array<Layout>({{2, 14, true}, {5, 16, false}, {6, 4, true}, {10, 16, true}});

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
inline constexpr uint16_t kP2Didis = 0xE9FE, kP5Didis = 0xFE8A, kP6Didis = 0xFE4E;
static_assert(out_register(2) == 0xFFA6 && out_register(10) == 0xFFB6 && in_register(2) == 0xFF84);
static_assert(iocr_register(10) == 0xE940 && omr_register(10) == 0xE9E8 && pocon_register(6) == 0xE8AC);

inline constexpr auto kRegisters = [] {
    std::array<RegisterRange, 5 * kPorts.size() - 4 + 3> out{};  // P5 has no outputs, so only its IN
    size_t k = 0;
    for (const Layout& p : kPorts) {
        const size_t n = p.number;
        out[k++] = {in_register(n), in_register(n), Access::Plain, Access::Device};
        if (p.outputs) {
            out[k++] = {out_register(n), out_register(n), Access::Plain, Access::Device};
            out[k++] = {omr_register(n), omr_register(n) + 2, Access::Plain, Access::Device};
            out[k++] = {iocr_register(n), iocr_register(n) + 2 * (p.pins - 1u), Access::Plain, Access::Device};
            out[k++] = {pocon_register(n), pocon_register(n)};
        }
    }
    for (const uint32_t r : {kP2Didis, kP5Didis, kP6Didis}) {
        out[k++] = {r, r};
    }
    return out;
}();
}  // namespace ports

namespace multican {
inline constexpr uint32_t kId = kCanBase + 0x08, kFdr = kCanBase + 0x0C, kList = kCanBase + 0x100, kMspnd = kCanBase + 0x140,
                   kMsid = kCanBase + 0x180, kMsimask = kCanBase + 0x1C0, kPanctrl = kCanBase + 0x1C4, kPanctrh = kCanBase + 0x1C6,
                   kMcr = kCanBase + 0x1C8, kMitr = kCanBase + 0x1CC;
// of a node, from kCanBase + 200h + 100h * n
inline constexpr uint32_t kNcr = 0x00, kNsr = 0x04, kNipr = 0x08, kNpcr = 0x0C, kNbtrl = 0x10, kNbtrh = 0x12, kNecnt = 0x14, kNfcr = 0x18;
// of a message object
inline constexpr uint32_t kMofcrl = 0x00, kMofcrh = 0x02, kMoiprl = 0x08, kMoamrl = 0x0C, kMoamrh = 0x0E, kModata = 0x10, kMoarl = 0x18,
                   kMoarh = 0x1A, kMostatl = 0x1C, kMostath = 0x1E;

constexpr uint32_t node_base(size_t node) {
    return kCanBase + 0x200 + uint32_t(0x100 * node);
}
constexpr uint32_t object_base(size_t object) {
    return kCanBase + 0x1000 + uint32_t(0x20 * object);
}

inline constexpr auto kRegisters = [] {
    constexpr auto kShared = std::to_array<RegisterRange>({
        {kCanBase, kCanBase + 0x0E},
        {kList, kList + 0x1E, Access::Plain, Access::Device},
        {kMspnd, kMspnd + 0x1E, Access::Plain, Access::Device},
        {kMsid, kMsid + 0x1E, Access::Plain, Access::Device},
        {kMsimask, kMitr + 2, Access::Plain, Access::Device},
    });
    std::array<RegisterRange, kShared.size() + kCanNodes + 2 * kMessageObjects> out{};
    auto at = std::ranges::copy(kShared, out.begin()).out;
    for (size_t k = 0; k < kCanNodes; k++) {
        *at++ = {node_base(k), node_base(k) + 0x1A, Access::Plain, Access::Device};
    }
    for (size_t k = 0; k < kMessageObjects; k++) {
        // Looked at when a frame starts or ends; only the control register does something at once.
        *at++ = {object_base(k), object_base(k) + kMoarh};
        *at++ = {object_base(k) + kMostatl, object_base(k) + kMostath, Access::Plain, Access::Device};
    }
    return out;
}();
}  // namespace multican

}  // namespace sim::xc2300d::layout
