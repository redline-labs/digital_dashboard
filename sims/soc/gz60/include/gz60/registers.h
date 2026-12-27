// The MC68HC908GZ60's registers by address, under the data sheet's names ("I/O registers"; the MSCAN08's from its own
// chapter). A timer's 16-bit register, and an MSCAN buffer's identifier, is one here.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

#include "gz60/map.h"

namespace sim::gz60 {

struct NamedRegister {
    std::string_view name;
    uint16_t address;
    uint8_t bytes = 1;
};

inline constexpr auto kRegisterNames = std::to_array<NamedRegister>({
    {"PTA", 0x00}, {"PTB", 0x01}, {"PTC", 0x02}, {"PTD", 0x03}, {"DDRA", 0x04}, {"DDRB", 0x05}, {"DDRC", 0x06},
    {"DDRD", 0x07}, {"PTE", 0x08}, {"SCPSC", 0x09}, {"SCIACTL", 0x0A}, {"SCIADAT", 0x0B}, {"DDRE", 0x0C},
    {"PTAPUE", 0x0D}, {"PTCPUE", 0x0E}, {"PTDPUE", 0x0F}, {"SPCR", 0x10}, {"SPSCR", 0x11}, {"SPDR", 0x12},
    {"SCC1", 0x13}, {"SCC2", 0x14}, {"SCC3", 0x15}, {"SCS1", 0x16}, {"SCS2", 0x17}, {"SCDR", 0x18}, {"SCBR", 0x19},
    {"INTKBSCR", 0x1A}, {"INTKBIER", 0x1B}, {"TBCR", 0x1C}, {"INTSCR", 0x1D}, {"CONFIG2", 0x1E}, {"CONFIG1", 0x1F},
    {"T1SC", 0x20}, {"T1CNT", 0x21, 2}, {"T1MOD", 0x23, 2}, {"T1SC0", 0x25}, {"T1CH0", 0x26, 2}, {"T1SC1", 0x28},
    {"T1CH1", 0x29, 2}, {"T2SC", 0x2B}, {"T2CNT", 0x2C, 2}, {"T2MOD", 0x2E, 2}, {"T2SC0", 0x30}, {"T2CH0", 0x31, 2},
    {"T2SC1", 0x33}, {"T2CH1", 0x34, 2}, {"PCTL", 0x36}, {"PBWC", 0x37}, {"PMSH", 0x38}, {"PMSL", 0x39},
    {"PMRS", 0x3A}, {"ADSCR", 0x3C}, {"ADRH", 0x3D}, {"ADRL", 0x3E}, {"ADCLK", 0x3F},
    {"PTF", 0x440}, {"PTG", 0x441}, {"DDRF", 0x444}, {"DDRG", 0x445},
    {"T2SC2", 0x456}, {"T2CH2", 0x457, 2}, {"T2SC3", 0x459}, {"T2CH3", 0x45A, 2}, {"T2SC4", 0x45C},
    {"T2CH4", 0x45D, 2}, {"T2SC5", 0x45F}, {"T2CH5", 0x460, 2},
    {"CMCR0", 0x500}, {"CMCR1", 0x501}, {"CBTR0", 0x502}, {"CBTR1", 0x503}, {"CRFLG", 0x504}, {"CRIER", 0x505},
    {"CTFLG", 0x506}, {"CTCR", 0x507}, {"CIDAC", 0x508}, {"CRXERR", 0x50E}, {"CTXERR", 0x50F}, {"CIDAR0", 0x510},
    {"CIDAR1", 0x511}, {"CIDAR2", 0x512}, {"CIDAR3", 0x513}, {"CIDMR0", 0x514}, {"CIDMR1", 0x515}, {"CIDMR2", 0x516},
    {"CIDMR3", 0x517},
    {"RXIDR0", 0x540}, {"RXIDR1", 0x541}, {"RXIDR2", 0x542}, {"RXIDR3", 0x543}, {"RXDLR", 0x54C},
    {"TX0IDR0", 0x550}, {"TX0IDR1", 0x551}, {"TX0IDR2", 0x552}, {"TX0IDR3", 0x553}, {"TX0DLR", 0x55C}, {"TX0TBPR", 0x55D},
    {"TX1IDR0", 0x560}, {"TX1IDR1", 0x561}, {"TX1IDR2", 0x562}, {"TX1IDR3", 0x563}, {"TX1DLR", 0x56C}, {"TX1TBPR", 0x56D},
    {"TX2IDR0", 0x570}, {"TX2IDR1", 0x571}, {"TX2IDR2", 0x572}, {"TX2IDR3", 0x573}, {"TX2DLR", 0x57C}, {"TX2TBPR", 0x57D},
    {"SRSR", 0xFE01}, {"FL2CR", 0xFE08}, {"FL1CR", 0xFF88}, {"COPCTL", 0xFFFF},
});
static_assert(std::ranges::all_of(kRegisterNames, [](const NamedRegister& r) {
    const auto in = [&r](const auto& w) { return r.address >= w.base && r.address + r.bytes <= w.base + w.size; };
    return std::ranges::any_of(kWindows, in) || std::ranges::any_of(kWindowsInFlash, in);
}), "a register where no module has any");
static_assert(std::ranges::adjacent_find(kRegisterNames, [](const NamedRegister& a, const NamedRegister& b) {
                  return b.address < a.address + a.bytes;
              }) == kRegisterNames.end(), "in order, and none lies in another");

}  // namespace sim::gz60
