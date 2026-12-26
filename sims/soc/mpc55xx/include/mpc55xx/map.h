// The MPC5554's memory map and interrupt sources (MPC5554 RM, tables 1-2 and 10-9), checked at compile time. The SoC
// (mpc55xx/soc.h) maps its modules and stubs from these tables.
#pragma once

#include <array>
#include <cstdint>

#include "common/soc_map.h"
#include "flexcan/variant.h"

namespace sim::mpc55xx {

namespace map {
inline constexpr uint32_t kFlash = 0x00000000, kFlashSize = 0x00200000;
inline constexpr uint32_t kExternal = 0x20000000;
inline constexpr uint32_t kSram = 0x40000000, kSramSize = 0x00010000;
inline constexpr uint32_t kBridgeA = 0xC3F00000, kBridgeB = 0xFFF00000;
inline constexpr uint32_t kIntc = 0xFFF48000, kEsciA = 0xFFFB0000, kFlexCanA = 0xFFFC0000, kFlexCanB = 0xFFFC4000,
                          kFlexCanC = 0xFFFC8000;
}  // namespace map

// The FlexCANs: enabled and frozen out of reset, with one mask register for most buffers. MCR bit 0x0080 always reads 1.
namespace detail {
inline constexpr auto kFlexCanGroups = [] {
    std::array<peripherals::flexcan::BufferGroup, 18> groups{};
    for (uint8_t k = 0; k < 16; ++k) {
        groups[k] = {k, 1};
    }
    groups[16] = {16, 16};
    groups[17] = {32, 32};
    return groups;
}();
}  // namespace detail
inline constexpr peripherals::flexcan::Variant kFlexCan{.buffers = 64,
                                                        .mcr_out_of_reset = 0x5980,
                                                        .mcr_bits = peripherals::flexcan::Mcr::kBase,
                                                        .mcr_fixed = 0x0080,
                                                        .groups = detail::kFlexCanGroups};
static_assert(peripherals::flexcan::is_sound(kFlexCan), "the MPC5554's FlexCAN");

// INTC sources: each FlexCAN's bus off and error, its buffers 0..15, then 16..31 and 32..63.
struct FlexCanSources {
    int bus_off;
    int error;
    int buffer0;
    int buffers_16_31;
    int buffers_32_63;
};
inline constexpr FlexCanSources kFlexCanASources{152, 153, 155, 171, 172};
inline constexpr FlexCanSources kFlexCanBSources{280, 281, 283, 299, 300};
inline constexpr FlexCanSources kFlexCanCSources{173, 174, 176, 192, 193};

// The modules modelled.
enum class Module : uint8_t { Intc, FlexCanA, FlexCanB, FlexCanC, EsciA };

inline constexpr auto kWindows = std::to_array<common::Window<Module>>({
    {Module::Intc, map::kIntc, 0x4000},
    {Module::EsciA, map::kEsciA, 0x4000},
    {Module::FlexCanA, map::kFlexCanA, 0x4000},
    {Module::FlexCanB, map::kFlexCanB, 0x4000},
    {Module::FlexCanC, map::kFlexCanC, 0x4000},
});

inline constexpr common::RegisterValue kPllLocked[] = {{0x04, 0x00000008}};  // SYNSR: LOCK
inline constexpr common::RegisterValue kPartId[] = {{0x04, 0x55540000}};     // MIDR: MPC5554

// The rest: storage, with what their status registers must say.
inline constexpr auto kStubs = std::to_array<common::StubWindow>({
    {.name = "fmpll", .base = 0xC3F80000, .size = 0x4000, .fixed = kPllLocked},
    {.name = "flash_ctrl", .base = 0xC3F88000, .size = 0x4000},
    {.name = "siu", .base = 0xC3F90000, .size = 0x4000, .fixed = kPartId},
    {.name = "emios", .base = 0xC3FA0000, .size = 0x4000},
    {.name = "etpu", .base = 0xC3FC0000, .size = 0x4000},
    {.name = "etpu_ram", .base = 0xC3FC8000, .size = 0x4000},
    {.name = "etpu_code", .base = 0xC3FD0000, .size = 0x8000},
    {.name = "pbridge_a", .base = map::kBridgeA, .size = 0x4000},
    {.name = "pbridge_b", .base = map::kBridgeB, .size = 0x4000},
    {.name = "xbar", .base = 0xFFF04000, .size = 0x4000},
    {.name = "ecsm", .base = 0xFFF40000, .size = 0x4000},
    {.name = "edma", .base = 0xFFF44000, .size = 0x4000},
    {.name = "eqadc", .base = 0xFFF80000, .size = 0x4000},
    {.name = "dspi_a", .base = 0xFFF90000, .size = 0x4000},
    {.name = "dspi_b", .base = 0xFFF94000, .size = 0x4000},
    {.name = "dspi_c", .base = 0xFFF98000, .size = 0x4000},
    {.name = "dspi_d", .base = 0xFFF9C000, .size = 0x4000},
    {.name = "esci_b", .base = 0xFFFB4000, .size = 0x4000},
});

inline constexpr std::array<common::AddressRange, 2> kMemory{{{map::kFlash, map::kFlashSize}, {map::kSram, map::kSramSize}}};

// Everything the part itself answers: what a board adds has to be clear of it.
inline constexpr auto kOnChip = common::ranges_of(kMemory, kWindows, kStubs);
static_assert(common::are_disjoint(kOnChip), "two of the MPC5554's areas overlap");
static_assert(common::are_aligned(kOnChip, 0x1000), "the e200 machine maps whole pages");
static_assert(common::has_every_module(kWindows, Module::EsciA), "a module has no registers");

}  // namespace sim::mpc55xx
