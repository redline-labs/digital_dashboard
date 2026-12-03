// The Zynq-7000 PS's physical address map and its interrupt IDs (UG585 v1.7, table 4-1 and table 7-4), as tables
// checked at compile time: every window page-aligned and none overlapping another.
#pragma once

#include <cstdint>
#include <string_view>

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

// A device window on the bus. The memories (DDR, OCM, linear QSPI, the PL ports) are placed by the SoC and the board;
// these are the register windows, the SoC's fixed part.
struct Window {
    std::string_view name;
    uint32_t base;
    uint32_t size;
};

inline constexpr Window kWindows[] = {
    {"uart0", map::kUart0, 0x1000},        {"uart1", map::kUart1, 0x1000},   {"usb0", map::kUsb0, 0x1000},
    {"usb1", map::kUsb1, 0x1000},          {"i2c0", map::kI2c0, 0x1000},     {"i2c1", map::kI2c1, 0x1000},
    {"spi0", map::kSpi0, 0x1000},          {"spi1", map::kSpi1, 0x1000},     {"can0", map::kCan0, 0x1000},
    {"can1", map::kCan1, 0x1000},          {"gpio", map::kGpio, 0x1000},     {"gem0", map::kGem0, 0x1000},
    {"gem1", map::kGem1, 0x1000},          {"qspi", map::kQspi, 0x1000},     {"smc", map::kSmc, 0x1000},
    {"sdio0", map::kSdio0, 0x1000},        {"sdio1", map::kSdio1, 0x1000},   {"slcr", map::kSlcr, 0x1000},
    {"ttc0", map::kTtc0, 0x1000},          {"ttc1", map::kTtc1, 0x1000},     {"dmac_s", map::kDmacSecure, 0x1000},
    {"dmac_ns", map::kDmacNonSecure, 0x1000}, {"swdt", map::kSwdt, 0x1000}, {"ddrc", map::kDdrc, 0x1000},
    {"devcfg", map::kDevcfg, 0x1000},      {"axi_hp", map::kAxiHp, 0x4000}, {"ocm_ctrl", map::kOcmController, 0x1000},
    {"mpcore", map::kMpCore, 0x2000},      {"l2c", map::kL2c, 0x1000},
};

namespace detail {
constexpr bool windows_valid() {
    for (const Window& a : kWindows) {
        if (a.base % 0x1000 != 0 || a.size % 0x1000 != 0 || a.size == 0) return false;
        for (const Window& b : kWindows) {
            if (&a != &b && a.base < b.base + b.size && b.base < a.base + a.size) return false;
        }
    }
    return true;
}
}  // namespace detail
static_assert(detail::windows_valid(), "a register window is unaligned or overlaps another");

// Interrupt IDs at the GIC: 0-15 software, 16-31 private to each core, 32-95 shared (UG585 table 7-4).
namespace irq {
inline constexpr unsigned kGlobalTimer = 27, kPrivateTimer = 29, kPrivateWatchdog = 30;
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
