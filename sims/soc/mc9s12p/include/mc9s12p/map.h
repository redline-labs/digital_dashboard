// Where everything in the MC9S12P32 is (S12P-Family Reference Manual, "Device Memory Map" and appendix D), checked at
// compile time. The SoC (mc9s12p/soc.h) builds its memory and maps its modules from these tables.
//
//   $0000-$03FF  registers             $0400-$13FF  D-Flash (4 KB)
//   $3800-$3FFF  RAM (2 KB)            $8000-$BFFF  P-Flash, the page in PPAGE ($E of reset)
//   $C000-$FFFF  P-Flash, page $F      elsewhere: nothing, and an access resets the part
//
// A larger S12P has more RAM and flash pages and the same modules.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "common/soc_map.h"
#include "hcs12/memmap.h"
#include "mc9s12p/cpmu.h"
#include "mc9s12p/mmc.h"
#include "mc9s12p/ports.h"

namespace sim::mc9s12p {

struct Memory {
    hcs12::Region kind;
    uint32_t base;
    uint32_t size;
};
inline constexpr auto kMemory = std::to_array<Memory>({
    {hcs12::Region::Flash, kDFlashLocal, kDFlashSize},
    {hcs12::Region::Ram, 0x3800, 0x0800},
    {hcs12::Region::Flash, kPageWindow, kPageSize},
    {hcs12::Region::Flash, kFixedPage, kPageSize},
});

enum class Module : uint8_t {
    Ports, Mmc, Cpmu, Tim, Atd, Flash, Can,
    // storage (mc9s12p/stub.h)
    Dbg, Pwm, Sci, Spi,
    // registers that read 0 (the manual's "reserved")
    Reserved,
};

inline constexpr auto kWindows = std::to_array<common::Window<Module>>({
    {Module::Ports, 0x0000, 0x0A},
    {Module::Mmc, 0x000A, 2, Mmc::kMode},
    {Module::Ports, 0x000C, 2, 0x0C},
    {Module::Reserved, 0x000E, 2},
    {Module::Mmc, 0x0010, 0x08, 0x10},
    {Module::Reserved, 0x0018, 2},
    {Module::Mmc, 0x001A, 2, Mmc::kPartId},
    {Module::Ports, 0x001C, 4, 0x1C},
    {Module::Dbg, 0x0020, 0x10},
    {Module::Reserved, 0x0030, 4},
    {Module::Cpmu, 0x0034, 0x0C},
    {Module::Tim, 0x0040, 0x30},
    {Module::Atd, 0x0070, 0x30},
    {Module::Pwm, 0x00A0, 0x28},
    {Module::Sci, 0x00C8, 8},
    {Module::Reserved, 0x00D0, 8},
    {Module::Spi, 0x00D8, 8},
    {Module::Reserved, 0x00E0, 0x20},
    {Module::Flash, 0x0100, 0x14},
    {Module::Reserved, 0x0114, 0x0C},
    {Module::Mmc, 0x0120, 1, Mmc::kIvbr},
    {Module::Reserved, 0x0121, 0x1F},
    {Module::Can, 0x0140, 0x40},
    {Module::Reserved, 0x0180, 0xC0},
    {Module::Ports, 0x0240, 0x40, Ports::kUpper},
    {Module::Reserved, 0x0280, 0x70},
    {Module::Cpmu, 0x02F0, 0x10, Cpmu::kHigh},
    {Module::Reserved, 0x0300, 0x100},
});

static_assert(std::ranges::none_of(kMemory, [](const Memory& m) {
    return m.kind == hcs12::Region::Device || m.kind == hcs12::Region::Unmapped;
}));
static_assert(common::are_disjoint(common::ranges_of(kMemory, kWindows), 0x10000), "two of the MC9S12P's areas overlap");
static_assert(common::has_every_module(kWindows, Module::Reserved), "a module has no registers");
static_assert([] {
    // the register block has no hole: one would reset the part where the manual says it reads 0
    uint32_t end = 0;
    for (const auto& w : kWindows) {
        if (w.base != end) {
            return false;
        }
        end = w.base + w.size;
    }
    return end == 0x0400;
}(), "the register block is not covered in order");

// Interrupt sources: the vector's low byte is $FE - 2n (table "Interrupt Vector Locations").
constexpr int source_at(uint8_t vector) {
    return (0xFE - vector) / 2;
}

}  // namespace sim::mc9s12p
