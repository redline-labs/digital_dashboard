// The BD992 board: its Zynq-7010 with 1 GB of DDR at 766.67 MHz, the Quad-SPI NOR flash holding the firmware as a
// unit holds it, the parts on I2C 1, the boot strap, and the programmable logic as far as the firmware needs it.
//
//   flash        64 MB serial NOR (JEDEC C2 20 1A). An installed .timg puts region A (the boot header, FSBL and boot
//                monitor) at 0 and region B (the compressed application) at kRegionB -- not the file laid end to end.
//                The monitor inflates the application to kAppBase and starts it at the sub-header's entry.
//   MIO 9        pulled high on the board; low makes the boot monitor stay in its own mode instead of starting the
//                application.
//   I2C 1        the RF front ends at 0x31-0x33 and 0x35-0x36, as registers that hold what is written (status reads
//                ready). Three 256-byte EUI-48 EEPROMs at 0x50-0x52, each holding a MAC address at 0xFA-0xFF in its
//                write-protected upper half: 0x50's is the Ethernet MAC's, 0x51's and 0x52's the USB network
//                interface's two ends (0x52's is also the unit's identity). The lower half takes what is written.
//                The unit's real addresses are its own; these are locally administered (kMacs). A temperature
//                sensor at 0x48 reads 25 C. The part at 0x41 is not fitted: it NACKs.
//   PL           what the bitstream devcfg loads puts there: a baseband per antenna, at kBaseband[0] and
//                kBaseband[1] (each one's identification register at +0 reads kBasebandId; the receiver is
//                dual-antenna, and with the second absent the firmware still lays its channels out for two antennas,
//                so the second antenna's land on the first baseband's narrower channels), three 16550 UARTs at 0x83C00000 + 0x10000 * n on PL interrupts 2-4, and
//                register storage for the rest of both general-purpose AXI ports. The first baseband's epoch, every
//                millisecond on PL interrupt 0, is what ticks the firmware's OS once the receiver runs.
//   Ethernet     GEM 0's management bus has the board's PHY, a Micrel KSZ9031RNX (Trimble's integration notes name
//                it), its link up; frames go to and come from the GEM's own callbacks. Its address is a strap that is
//                not known: the firmware scans every address and takes the first that answers.
#pragma once

#include <array>
#include <cstdint>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "bd992/board/baseband.h"
#include "bd992/board/pl.h"
#include "common/soc_map.h"
#include "eth_phy/eth_phy.h"
#include "i2c_regs/i2c_regs.h"
#include "ns16550/ns16550.h"
#include "spi_nor/spi_nor.h"
#include "zynq7000/soc.h"

namespace sim::bd992 {

inline constexpr uint64_t kCoreHz = 766'666'667;  // the global timer counts 383.33 ticks a microsecond
inline constexpr uint32_t kDdrBytes = 0x40000000;
inline constexpr uint32_t kFlashBytes = 64u << 20;
inline constexpr uint32_t kRegionB = 0x140000;
inline constexpr uint32_t kAppBase = 0x00100000;  // where the boot monitor inflates the application in DDR
inline constexpr unsigned kBootStrapPin = 9;

inline constexpr uint32_t kGp0 = zynq7000::map::kGp0, kGp1 = zynq7000::map::kGp1, kGpSize = zynq7000::map::kGpSize;
inline constexpr std::array<uint32_t, 2> kBaseband{0x60000000, 0x80000000};
inline constexpr uint32_t kBasebandId = 0x0002;
inline constexpr uint32_t kPlUart = 0x83C00000, kPlUartStride = 0x10000;
inline constexpr unsigned kPlUarts = 3, kPlUartIrq = 2;  // PL interrupt of the first
inline constexpr unsigned kEpochIrq = 0;                  // PL interrupt of the first baseband's epoch
inline constexpr uint64_t kPlUartRefHz = 100'000'000;     // assumed: the AXI clock
inline constexpr unsigned kPhyAddress = 0;
inline constexpr uint32_t kPhyId = 0x00221622;  // KSZ9031RNX: Micrel's OUI, model 0x22, revision 2
inline constexpr uint8_t kEepromAddress = 0x50, kEeproms = 3, kMacOffset = 0xFA, kTempSensorAddress = 0x48;
inline constexpr std::array<std::array<uint8_t, 6>, kEeproms> kMacs{{
    {0x02, 0x00, 0x5E, 0x10, 0x00, 0x01},
    {0x02, 0x00, 0x5E, 0x10, 0x00, 0x02},
    {0x02, 0x00, 0x5E, 0x10, 0x00, 0x03},
}};
inline constexpr std::array<uint8_t, 5> kRfAddresses = {0x31, 0x32, 0x33, 0x35, 0x36};

// What answers in the PL's two AXI ports: the epoch's page is cut out of the first baseband's window, and the UARTs out
// of the second port's.
enum class PlModule : uint8_t { Gp0, Gp1, Gp1High, Epoch, Uart0, Uart1, Uart2 };
inline constexpr uint32_t kEpochPage = kBaseband[0] + BasebandEpochPage::kPage, kAfterEpoch = kEpochPage + 0x1000;
inline constexpr uint32_t kAfterUarts = kPlUart + kPlUarts * kPlUartStride;
inline constexpr auto kPlWindows = std::to_array<common::Window<PlModule>>({
    {PlModule::Gp0, kGp0, kEpochPage - kGp0},
    {PlModule::Epoch, kEpochPage, 0x1000},
    {PlModule::Gp0, kAfterEpoch, kGp0 + kGpSize - kAfterEpoch, kAfterEpoch - kGp0},
    {PlModule::Gp1, kGp1, kPlUart - kGp1},
    {PlModule::Uart0, kPlUart, kPlUartStride},
    {PlModule::Uart1, kPlUart + kPlUartStride, kPlUartStride},
    {PlModule::Uart2, kPlUart + 2 * kPlUartStride, kPlUartStride},
    {PlModule::Gp1High, kAfterUarts, kGp1 + kGpSize - kAfterUarts},
});
static_assert(common::are_disjoint(common::ranges_of(kPlWindows)), "two of the PL's windows overlap");
static_assert(common::are_aligned(common::ranges_of(kPlWindows), 0x1000));
static_assert(common::has_every_module(kPlWindows, PlModule::Uart2));
static_assert([] {
    uint64_t covered = 0;
    for (const auto& w : kPlWindows) {
        if (w.base < kGp0 || uint64_t{w.base} + w.size > uint64_t{kGp1} + kGpSize) {
            return false;
        }
        covered += w.size;
    }
    return covered == 2 * uint64_t{kGpSize};
}(), "the PL's windows leave part of its two ports out, or are outside them");

struct BoardConfig {
    armv7::Engine engine = armv7::Engine::Jit;
};

class Board {
   public:
    explicit Board(BoardConfig config = {});
    Board(const Board&) = delete;
    Board& operator=(const Board&) = delete;

    zynq7000::Zynq7010 soc;
    std::vector<uint8_t> flash_bytes;  // the flash part's contents
    devices::SpiNor flash;
    std::array<std::shared_ptr<peripherals::Ns16550>, kPlUarts> pl_uart;
    std::vector<std::shared_ptr<PlWindow>> pl;
    std::shared_ptr<BasebandEpochPage> epoch;  // the OS tick, once the receiver runs
    std::vector<std::unique_ptr<devices::I2cRegisters>> rf;
    std::vector<std::unique_ptr<devices::I2cRegisters>> eeprom;
    std::unique_ptr<devices::I2cRegisters> temperature;
    devices::EthPhy phy{"phy", kPhyId};

    // The parts outside the SoC that hold state (the RF registers, the EEPROMs, the PHY), for snapshots.
    void save_parts(std::vector<uint8_t>& out) const;
    void load_parts(const uint8_t*& in);

    // Installs a .timg as a unit holds it: the rest of the flash erased, or with `keep_rest` left as it is (an
    // upgrade, which keeps what the firmware stored). Throws std::runtime_error naming what is wrong with the file,
    // before anything is changed.
    void install(std::span<const uint8_t> timg, bool keep_rest = false);
    // What tells this application from any other: a hash of it as the flash has it. "" if there is none.
    std::string application_hash() const;
    void install_file(const std::string& path, bool keep_rest = false);

    // The flash kept in a file, as a unit keeps it across power cycles: each program and erase is written to it as
    // it happens. An existing file is the flash, and `timg`, if given, is installed over it keeping the rest. A
    // missing file is created holding `timg` installed, which it then needs. Throws std::runtime_error naming what is
    // wrong; a file not this part's size, or a .timg that is not usable, is refused before anything is changed.
    void open_flash_file(const std::string& path, const std::string& timg);
    // Why writing to the file stopped, or empty. A failed write is not retried: what follows would be out of order.
    const std::string& flash_file_error() const {
        return flash_file_error_;
    }
    // After flash_bytes was replaced as a whole (a snapshot restored): the linear window and the file follow.
    void flash_replaced();

    // Power-on: the flash part and the SoC reset, then the BootROM's work.
    zynq7000::boot::Plan power_on();

   private:
    common::MmioDevice& device(PlModule module) const;
    void flash_changed(uint32_t offset, uint32_t length);
    void write_flash_file(uint32_t offset, uint32_t length);

    std::fstream flash_file_;
    std::string flash_file_error_;
};

}  // namespace sim::bd992
