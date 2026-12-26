// Where everything in the MC68HC908GZ60 is (data sheet, "Memory Map" and the register tables), checked at compile time.
// The SoC (gz60/soc.h) builds its memory and maps its modules from these tables.
//
//   $0000-$003F  I/O registers           $0040-$043F  RAM-1 (1 KB)
//   $0440-$0461  I/O (PTF/PTG, TIM2 2-5)  $0462-$04FF  FLASH-2
//   $0500-$057F  MSCAN08                 $0580-$097F  RAM-2 (1 KB)
//   $0980-$1B7F  FLASH-2                 $1E20-$7FFF  FLASH-2
//   $8000-$FDFF  FLASH-1                 $FE00-$FE1F  SIM, FL2CR, break
//   $FE20-$FF7F  monitor ROM             $FF80-$FFFF  FLASH-1 (FLxBPR, FL1CR at $FF88, vectors; COPCTL at $FFFF)
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "common/soc_map.h"
#include "gz60/flash.h"
#include "gz60/sim_module.h"
#include "hc08/memmap.h"

namespace sim::gz60 {

struct Memory {
    hc08::Region kind;
    uint32_t base;
    uint32_t size;
};
inline constexpr auto kMemory = std::to_array<Memory>({
    {hc08::Region::Ram, 0x0040, 0x0400},
    {hc08::Region::Flash, 0x0462, 0x0500 - 0x0462},
    {hc08::Region::Ram, 0x0580, 0x0400},
    {hc08::Region::Flash, 0x0980, 0x1B80 - 0x0980},
    {hc08::Region::Flash, 0x1E20, 0x8000 - 0x1E20},
    {hc08::Region::Flash, 0x8000, 0xFE00 - 0x8000},
    {hc08::Region::Rom, 0xFE20, 0xFF80 - 0xFE20},
    {hc08::Region::Flash, 0xFF80, 0x10000 - 0xFF80},
});

enum class Module : uint8_t {
    Sim, Cgm, Ports, Cop, Tim1, Tim2, Timebase, Adc, Flash, Mscan,
    // storage (gz60/stub.h)
    Spi, Sci, Esci, Kbi, IrqControl, Io2,
};

inline constexpr auto kWindows = std::to_array<common::Window<Module>>({
    {Module::Ports, 0x0000, 9},  // PTA..PTD, DDRA..DDRD, PTE
    {Module::Esci, 0x0009, 3},   // SCPSC, SCIACTL, SCIADAT
    {Module::Ports, 0x000C, 4, 0x0C},
    {Module::Spi, 0x0010, 3},
    {Module::Sci, 0x0013, 7},
    {Module::Kbi, 0x001A, 2},
    {Module::Timebase, 0x001C, 1},
    {Module::IrqControl, 0x001D, 1},
    {Module::Sim, 0x001E, 2, SimModule::kConfig2},
    {Module::Tim1, 0x0020, 11},
    {Module::Tim2, 0x002B, 11},
    {Module::Cgm, 0x0036, 5},
    {Module::Adc, 0x003C, 4},
    {Module::Ports, 0x0440, 2, 0x40},
    {Module::Io2, 0x0442, 2, 0x02},
    {Module::Ports, 0x0444, 2, 0x44},
    {Module::Io2, 0x0446, 0x10, 0x06},
    {Module::Tim2, 0x0456, 12, 11},
    {Module::Mscan, 0x0500, 0x80},
    {Module::Sim, 0xFE00, 8},
    {Module::Flash, 0xFE08, 1, FlashController::kFl2cr},
    {Module::Sim, 0xFE09, 0x17, 0x09},
});
// Registers in the middle of FLASH-1.
inline constexpr auto kWindowsInFlash = std::to_array<common::Window<Module>>({
    {Module::Flash, 0xFF88, 1, FlashController::kFl1cr},
    {Module::Cop, 0xFFFF, 1},
});

static_assert(std::ranges::none_of(kMemory, [](const Memory& m) {
    return m.kind == hc08::Region::Device || m.kind == hc08::Region::Unmapped;
}));
static_assert(common::are_disjoint(common::ranges_of(kMemory, kWindows), 0x10000), "two of the GZ60's areas overlap");
static_assert(common::are_disjoint(common::ranges_of(kWindowsInFlash), 0x10000));
static_assert([] {
    for (const auto& w : kWindowsInFlash) {
        for (const Memory& m : kMemory) {
            if (w.base >= m.base && w.base + w.size <= m.base + m.size) {
                if (m.kind != hc08::Region::Flash) {
                    return false;
                }
            } else if (w.base < m.base + m.size && m.base < w.base + w.size) {
                return false;
            }
        }
    }
    return true;
}(), "a register meant to be in the flash is somewhere else");
static_assert([] {
    std::array<common::Window<Module>, kWindows.size() + kWindowsInFlash.size()> all{};
    std::ranges::copy(kWindowsInFlash, std::ranges::copy(kWindows, all.begin()).out);
    return common::has_every_module(all, Module::Io2);
}(), "a module has no registers");

}  // namespace sim::gz60
