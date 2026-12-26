// The Zynq-7000 PS's physical address map and its interrupt IDs (UG585 v1.7, table 4-1 and table 7-4), as tables
// checked at compile time. The SoC (zynq7000/soc.h) maps its modules and stubs from them.
#pragma once

#include <array>
#include <cstdint>

#include "common/soc_map.h"

namespace sim::zynq7000 {

namespace map {
// Memory
inline constexpr uint32_t kDdr = 0x00000000, kDdrMax = 0x40000000;   // DDR, up to 1 GB, under the low OCM
inline constexpr uint32_t kOcmLow = 0x00000000;                     // 64 KB blocks 0-3 where OCM_CFG puts them
inline constexpr uint32_t kOcmHigh = 0xFFFC0000, kOcmSize = 0x00040000;
inline constexpr uint32_t kOcmBlock = 0x00010000;
inline constexpr uint32_t kGp0 = 0x40000000, kGp1 = 0x80000000, kGpSize = 0x40000000;  // M_AXI_GP0/1 (the PL)
inline constexpr uint32_t kLinearQspi = 0xFC000000, kLinearQspiSize = 0x02000000;

// I/O peripherals
inline constexpr uint32_t kUart0 = 0xE0000000, kUart1 = 0xE0001000;
inline constexpr uint32_t kUsb0 = 0xE0002000, kUsb1 = 0xE0003000;
inline constexpr uint32_t kI2c0 = 0xE0004000, kI2c1 = 0xE0005000;
inline constexpr uint32_t kSpi0 = 0xE0006000, kSpi1 = 0xE0007000;
inline constexpr uint32_t kCan0 = 0xE0008000, kCan1 = 0xE0009000;
inline constexpr uint32_t kGpio = 0xE000A000;
inline constexpr uint32_t kGem0 = 0xE000B000, kGem1 = 0xE000C000;
inline constexpr uint32_t kQspi = 0xE000D000, kSmc = 0xE000E000;
inline constexpr uint32_t kSdio0 = 0xE0100000, kSdio1 = 0xE0101000;

// System-level control and the APU's private region
inline constexpr uint32_t kSlcr = 0xF8000000;
inline constexpr uint32_t kTtc0 = 0xF8001000, kTtc1 = 0xF8002000;
inline constexpr uint32_t kDmacSecure = 0xF8003000, kDmacNonSecure = 0xF8004000;
inline constexpr uint32_t kSwdt = 0xF8005000, kDdrc = 0xF8006000, kDevcfg = 0xF8007000;
inline constexpr uint32_t kAxiHp = 0xF8008000, kOcmController = 0xF800C000;
inline constexpr uint32_t kMpCore = 0xF8F00000;  // SCU, GIC CPU interface, global timer, private timers; distributor
inline constexpr uint32_t kL2c = 0xF8F02000;
}  // namespace map

// The modules modelled.
enum class Module : uint8_t {
    MpCore, Slcr, Uart0, Uart1, I2c0, I2c1, Gpio, Qspi, Devcfg, Can0, Can1, Sdio0, Sdio1, Gem0, Gem1, Dmac, L2c,
};

inline constexpr auto kWindows = std::to_array<common::Window<Module>>({
    {Module::Uart0, map::kUart0, 0x1000},
    {Module::Uart1, map::kUart1, 0x1000},
    {Module::I2c0, map::kI2c0, 0x1000},
    {Module::I2c1, map::kI2c1, 0x1000},
    {Module::Can0, map::kCan0, 0x1000},
    {Module::Can1, map::kCan1, 0x1000},
    {Module::Gpio, map::kGpio, 0x1000},
    {Module::Gem0, map::kGem0, 0x1000},
    {Module::Gem1, map::kGem1, 0x1000},
    {Module::Qspi, map::kQspi, 0x1000},
    {Module::Sdio0, map::kSdio0, 0x1000},
    {Module::Sdio1, map::kSdio1, 0x1000},
    {Module::Slcr, map::kSlcr, 0x1000},
    // one controller behind both its secure and its non-secure window: security is not modelled
    {Module::Dmac, map::kDmacSecure, 0x1000},
    {Module::Dmac, map::kDmacNonSecure, 0x1000},
    {Module::Devcfg, map::kDevcfg, 0x1000},
    {Module::MpCore, map::kMpCore, 0x2000},
    {Module::L2c, map::kL2c, 0x1000},
});

inline constexpr common::RegisterValue kDdrNormal[] = {{0x054, 0x1}};         // the mode status: normal operation
inline constexpr common::RegisterValue kUsbReset[] = {{0x140, 1u << 1}};      // USBCMD: a controller reset is done at once

// The rest: storage.
inline constexpr auto kStubs = std::to_array<common::StubWindow>({
    // the DDR controller's timing registers are electrical, and writes to them expected
    {.name = "ddrc", .base = map::kDdrc, .size = 0x1000, .fixed = kDdrNormal, .log_writes = false},
    {.name = "usb0", .base = map::kUsb0, .size = 0x1000, .self_clearing = kUsbReset},
    {.name = "usb1", .base = map::kUsb1, .size = 0x1000, .self_clearing = kUsbReset},
    {.name = "spi0", .base = map::kSpi0, .size = 0x1000},
    {.name = "spi1", .base = map::kSpi1, .size = 0x1000},
    {.name = "smc", .base = map::kSmc, .size = 0x1000},
    {.name = "ttc0", .base = map::kTtc0, .size = 0x1000},
    {.name = "ttc1", .base = map::kTtc1, .size = 0x1000},
    {.name = "swdt", .base = map::kSwdt, .size = 0x1000},
    {.name = "axi_hp", .base = map::kAxiHp, .size = 0x4000},
    {.name = "ocm_ctrl", .base = map::kOcmController, .size = 0x1000},
});

// Where memory and the programmable logic are, whatever the board fits.
inline constexpr std::array<common::AddressRange, 5> kMemory{{{map::kDdr, map::kDdrMax},
                                                              {map::kGp0, map::kGpSize},
                                                              {map::kGp1, map::kGpSize},
                                                              {map::kLinearQspi, map::kLinearQspiSize},
                                                              {map::kOcmHigh, map::kOcmSize}}};

namespace detail {
inline constexpr auto kAll = common::ranges_of(kMemory, kWindows, kStubs);
}  // namespace detail
static_assert(common::are_disjoint(detail::kAll), "two of the Zynq's areas overlap");
static_assert(common::are_aligned(detail::kAll, 0x1000), "the armv7 machine maps whole pages");
static_assert(common::has_every_module(kWindows, Module::L2c), "a module has no registers");

// Interrupt IDs at the GIC: 0-15 software, 16-31 private to each core, 32-95 shared (UG585 table 7-4).
namespace irq {
inline constexpr unsigned kGlobalTimer = 27, kPrivateTimer = 29, kPrivateWatchdog = 30;
inline constexpr unsigned kFirstShared = 32;
inline constexpr unsigned kL2 = 34, kOcm = 35, kDevcfg = 40, kSwdt = 41;
inline constexpr unsigned kTtc0 = 42;  // 42-44, one per counter
inline constexpr unsigned kDmacAbort = 45, kDmac0 = 46, kDmac4 = 72;  // DMAC events 0-3 are 46-49, 4-7 are 72-75
inline constexpr unsigned kQspi = 51, kGpio = 52, kUsb0 = 53, kGem0 = 54, kSdio0 = 56, kI2c0 = 57, kSpi0 = 58;
inline constexpr unsigned kUart0 = 59, kCan0 = 60;
inline constexpr unsigned kTtc1 = 69;  // 69-71
inline constexpr unsigned kUsb1 = 76, kGem1 = 77, kSdio1 = 79, kI2c1 = 80, kSpi1 = 81, kUart1 = 82, kCan1 = 83;
inline constexpr unsigned kPl0 = 61;   // PL 0-7 are 61-68, PL 8-15 are 84-91
inline constexpr unsigned kCount = 96;
}  // namespace irq

}  // namespace sim::zynq7000
