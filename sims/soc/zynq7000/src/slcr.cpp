#include "zynq7000/slcr.h"

#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

// The registers whose reset value is not zero (UG585 v1.7, appendix B.28), but for the two computed on read
// (SLCR_LOCKSTA, PLL_STATUS) and the MIO pins (below). The FSBL's register table writes most of these by
// read-modify-write: a zero reset leaves the bits it does not touch wrong.
struct ResetValue {
    uint32_t offset;
    uint32_t value;
};
constexpr ResetValue kResetValues[] = {
    {0x100, 0x0001A008},  // ARM_PLL_CTRL
    {0x104, 0x0001A008},  // DDR_PLL_CTRL
    {0x108, 0x0001A008},  // IO_PLL_CTRL
    {0x110, 0x00177EA0},  // ARM_PLL_CFG
    {0x114, 0x00177EA0},  // DDR_PLL_CFG
    {0x118, 0x00177EA0},  // IO_PLL_CFG
    {0x120, 0x1F000400},  // ARM_CLK_CTRL
    {0x124, 0x18400003},  // DDR_CLK_CTRL
    {0x128, 0x01E03201},  // DCI_CLK_CTRL
    {0x12C, 0x01FFCCCD},  // APER_CLK_CTRL
    {0x130, 0x00101941},  // USB0_CLK_CTRL
    {0x134, 0x00101941},  // USB1_CLK_CTRL
    {0x138, 0x00000001},  // GEM0_RCLK_CTRL
    {0x13C, 0x00000001},  // GEM1_RCLK_CTRL
    {0x140, 0x00003C01},  // GEM0_CLK_CTRL
    {0x144, 0x00003C01},  // GEM1_CLK_CTRL
    {0x148, 0x00003C21},  // SMC_CLK_CTRL
    {0x14C, 0x00002821},  // LQSPI_CLK_CTRL
    {0x150, 0x00001E03},  // SDIO_CLK_CTRL
    {0x154, 0x00003F03},  // UART_CLK_CTRL
    {0x158, 0x00003F03},  // SPI_CLK_CTRL
    {0x15C, 0x00501903},  // CAN_CLK_CTRL
    {0x164, 0x00000F03},  // DBG_CLK_CTRL
    {0x168, 0x00000F01},  // PCAP_CLK_CTRL
    {0x170, 0x00101800},  // FPGA0_CLK_CTRL
    {0x17C, 0x00010000},  // FPGA0_THR_STA
    {0x180, 0x00101800},  // FPGA1_CLK_CTRL
    {0x18C, 0x00010000},  // FPGA1_THR_STA
    {0x190, 0x00101800},  // FPGA2_CLK_CTRL
    {0x19C, 0x00010000},  // FPGA2_THR_STA
    {0x1A0, 0x00101800},  // FPGA3_CLK_CTRL
    {0x1AC, 0x00010000},  // FPGA3_THR_STA
    {0x1C4, 0x00000001},  // CLK_621_TRUE
    {0x240, 0x01F33F0F},  // FPGA_RST_CTRL
    {0x258, 0x00400000},  // REBOOT_STATUS
    {0x80C, 0xFFFFFFFF},  // MIO_MST_TRI0
    {0x810, 0x003FFFFF},  // MIO_MST_TRI1
    {0xB40, 0x00000800},  // DDRIOB_ADDR0
    {0xB44, 0x00000800},  // DDRIOB_ADDR1
    {0xB48, 0x00000800},  // DDRIOB_DATA0
    {0xB4C, 0x00000800},  // DDRIOB_DATA1
    {0xB50, 0x00000800},  // DDRIOB_DIFF0
    {0xB54, 0x00000800},  // DDRIOB_DIFF1
    {0xB58, 0x00000800},  // DDRIOB_CLOCK
    {0xB70, 0x00000020},  // DDRIOB_DCI_CTRL
};
// MIO_PIN_00..53: 0x1601 (pulled up, tri-stated), but pins 2 to 8 at 0x601 (no pull-up)
constexpr uint32_t kMioPin0 = 0x700, kMioPins = 54, kMioPullUp = 0x1601, kMioNoPullUp = 0x601;

sim::model_gap::Once<1> write_while_locked;
sim::model_gap::Once<1> cpu_reset;

}  // namespace

Slcr::Slcr(uint32_t id_code, uint32_t boot_mode) : MmioDevice("slcr"), id_code_(id_code), boot_mode_(boot_mode) {
    reset();
}

uint32_t Slcr::read_word(uint32_t offset) const {
    switch (offset) {
        case slcr::kLock:
        case slcr::kUnlock:
            return 0;  // write-only
        case slcr::kLockStatus:
            return locked_ ? 1 : 0;
        case slcr::kPllStatus:
            return 0x3F;  // ARM, DDR, IO PLLs locked and stable
        case slcr::kBootMode:
            return boot_mode_;
        case slcr::kIdCode:
            return id_code_;
        case slcr::kDciStatus:
            return regs_.get32(offset) | (1u << 13);  // DONE: the calibration completes at once
        default:
            return regs_.get32(offset);
    }
}

uint32_t Slcr::read(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u), offset, size);
}

void Slcr::store(uint32_t offset, uint32_t value) {
    const uint32_t previous = regs_.get32(offset);
    regs_.set32(offset, value);
    if (offset == slcr::kOcmConfig && on_ocm_cfg) {
        on_ocm_cfg(value & 0xF);
    }
    if (offset == slcr::kCpuResetControl && value != previous) {
        sim::model_gap::warn(cpu_reset, "slcr: A9_CPU_RST_CTRL 0x{:x}: core resets and clock stops are not modelled",
                             value);
    }
}

void Slcr::set(uint32_t offset, uint32_t value) {
    store(offset & ~3u, value);
}

void Slcr::write(uint32_t offset, unsigned size, uint32_t value) {
    const uint32_t at = offset & ~3u;
    value = Word::merge(size == 4 ? 0 : read_word(at), offset, size, value);
    if (at == slcr::kLock) {
        if ((value & 0xFFFF) == slcr::kLockKey) {
            locked_ = true;
        }
        return;
    }
    if (at == slcr::kUnlock) {
        if ((value & 0xFFFF) == slcr::kUnlockKey) {
            locked_ = false;
        }
        return;
    }
    if (locked_) {
        sim::model_gap::warn(write_while_locked, "slcr: 0x{:03x} written (0x{:x}) while locked: dropped", at, value);
        return;
    }
    store(at, value);
}

void Slcr::reset() {
    regs_.clear();
    for (const ResetValue& r : kResetValues) {
        regs_.set32(r.offset, r.value);
    }
    for (uint32_t pin = 0; pin < kMioPins; ++pin) {
        regs_.set32(kMioPin0 + 4 * pin, pin >= 2 && pin <= 8 ? kMioNoPullUp : kMioPullUp);
    }
    locked_ = true;  // the BootROM leaves it locked; so does reset
}

void Slcr::save(std::vector<uint8_t>& out) const {
    regs_.save(out);
    common::put_value(out, locked_);
}

void Slcr::load(const uint8_t*& in) {
    regs_.load(in);
    common::get_value(in, locked_);
}

}  // namespace sim::zynq7000
