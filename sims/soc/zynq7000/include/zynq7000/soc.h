// The Zynq-7010: two Cortex-A9 cores and the processing system around them, fixed silicon.
//
// The SoC owns its machine, because the core count is part of the part: a 7z010 has two A9s, and a different count
// is a different part. It maps the memories (DDR, OCM wherever OCM_CFG puts it, linear Quad-SPI), the models (the
// MPCore region with the GIC and timers, the SLCR, both UARTs, the L2 cache controller as far as its maintenance
// operations completing) and a storage stub for every
// other register window in map.h's table, logged as model gaps.
//
// The BootROM is not in the tree and does not run: boot_rom() does its work for a non-secure Quad-SPI boot (UG585
// v1.7, 6.3), from the flash's bytes. It finds the header (boot::plan), applies its register initialization pairs
// through the bus, copies the image to OCM at 0 (or executes in place), and leaves the state the ROM leaves (6.3.12):
// MMU and caches off, both cores in Supervisor mode, 192 KB of OCM at 0 and 64 KB at 0xFFFF0000, CPU 1 in a WFE loop
// at 0xFFFFFE00 that jumps to whatever is written at 0xFFFFFFF0 (6.1.10), and CPU 0 at the image's start. On an
// error the ROM locks down: CPU 0 sleeps in a loop too, and REBOOT_STATUS holds the error code.
//
// Not yet modelled: Quad-SPI linear mode as a mode (the linear window is always mapped), the PL beyond devcfg's
// configuration handshake,
// TTC, SWDT, DMA and the rest -- stubs until the boot chain needs them.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "armv7/machine.h"
#include "common/can_bus.h"
#include "common/registers.h"
#include "zynq7000/boot_header.h"
#include "zynq7000/can.h"
#include "zynq7000/devcfg.h"
#include "zynq7000/gem.h"
#include "zynq7000/gpio.h"
#include "zynq7000/pl330.h"
#include "zynq7000/sdhci.h"
#include "zynq7000/i2c.h"
#include "zynq7000/qspi.h"
#include "zynq7000/map.h"
#include "zynq7000/mpcore.h"
#include "zynq7000/slcr.h"
#include "zynq7000/uart.h"

namespace sim::zynq7000 {

inline constexpr unsigned kCores = 2;

// PSS_IDCODE (UG585 B.28): revision, family 0x1B, subfamily 0x9, device, manufacturer 0x49 (Xilinx), and a 1.
constexpr uint32_t id_code(uint32_t revision, uint32_t device) {
    return revision << 28 | 0x1Bu << 21 | 0x9u << 17 | device << 12 | 0x49u << 1 | 1u;
}
inline constexpr uint32_t kDevice7z010 = 0x02;
static_assert(id_code(0, kDevice7z010) == 0x03722093, "the 7z010's JTAG ID code");

// BOOT_MODE[3:0] for the boot devices (UG585 table 6-4)
inline constexpr uint32_t kBootModeQspi = 0x1;

// The post-BootROM CPU 1 loop and its mailbox (6.1.10).
inline constexpr uint32_t kCpu1Loop = 0xFFFFFE00, kCpu1Mailbox = 0xFFFFFFF0;
inline constexpr uint32_t kLockdownLoop = 0xFFFFFE20;

struct SocConfig {
    armv7::Engine engine = armv7::Engine::Block;
    uint64_t core_hz = 666'666'667;
    uint64_t quantum_cycles = 1000;
    uint32_t ddr_bytes = 0x20000000;           // what the board fits, up to 1 GB
    uint64_t uart_ref_hz = 100'000'000;        // UART_CLK_CTRL's output (not yet derived from the SLCR)
    uint64_t can_ref_hz = 100'000'000;         // CAN_CLK_CTRL's output (likewise)
    uint32_t revision = 0;                     // PSS_IDCODE's revision field
    uint32_t boot_mode = kBootModeQspi;        // the mode pins
};

class Zynq7010 {
   public:
    explicit Zynq7010(SocConfig config = {});
    Zynq7010(const Zynq7010&) = delete;
    Zynq7010& operator=(const Zynq7010&) = delete;

    SocConfig cfg;
    armv7::Machine machine;

    uint8_t* ddr = nullptr;
    uint8_t* ocm = nullptr;          // 256 KB, block i at ocm + i * 64 KB
    uint8_t* linear_qspi = nullptr;  // the flash as linear mode reads it
    std::shared_ptr<MpCore> mpcore;
    std::shared_ptr<Slcr> slcr;
    std::array<std::shared_ptr<Uart>, 2> uart;
    std::array<std::shared_ptr<I2c>, 2> i2c;  // the board attaches its parts to each one's bus
    std::shared_ptr<Gpio> gpio;  // the board drives its inputs
    std::array<std::shared_ptr<Sdhci>, 2> sd;  // both slots empty
    std::array<std::shared_ptr<Gem>, 2> gem;
    std::shared_ptr<Pl330> dmac;
    std::shared_ptr<Qspi> qspi;  // I/O mode; the board puts its flash on it
    std::shared_ptr<Devcfg> devcfg;
    std::array<common::CanBus, 2> can_bus;  // the bus each controller is on; the board attaches the other nodes
    std::array<std::shared_ptr<CanPs>, 2> can;
    std::shared_ptr<common::MmioDevice> l2c;  // the L2C-310: maintenance completes at once
    std::vector<std::shared_ptr<common::MmioDevice>> stubs;

    // The Quad-SPI flash's contents (at most the linear window's 32 MB are visible). False if it is longer.
    bool load_flash(std::span<const uint8_t> bytes);

    // Power-on reset: the machine and every device, then the BootROM's work. The plan says what it did.
    boot::Plan reset();
    boot::Plan boot_rom();

    // Where OCM's four 64 KB blocks are: bit i of `ram_hi` set puts block i at 0xFFFC0000 + i * 64 KB, clear at
    // i * 64 KB (where DDR is seen otherwise). OCM_CFG's RAM_HI bits.
    void map_ocm(uint32_t ram_hi);

   private:
    common::StubModule<std::endian::little>& add_stub(const Window& w, std::vector<common::StubModule<std::endian::little>::Fixed> fixed = {},
                  bool log_writes = true);

    std::vector<uint8_t> flash_;
};

}  // namespace sim::zynq7000
