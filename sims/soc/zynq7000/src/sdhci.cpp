#include "zynq7000/sdhci.h"

#include "common/registers.h"
#include "common/snapshot_io.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

// register offsets (words)
constexpr uint32_t kCommand = 0x0C;       // transfer mode (15:0), command (31:16): writing the command issues it
constexpr uint32_t kPresentState = 0x24;
constexpr uint32_t kClock = 0x2C;         // clock control (15:0), timeout control (23:16), software reset (31:24)
constexpr uint32_t kStatus = 0x30;        // normal (15:0) and error (31:16) interrupt status, write one to clear
constexpr uint32_t kStatusEnable = 0x34;
constexpr uint32_t kSignalEnable = 0x38;
constexpr uint32_t kCapabilities = 0x40;
constexpr uint32_t kVersion = 0xFC;

constexpr uint32_t kResetAll = 1u << 24, kResetCmd = 1u << 25, kResetDat = 1u << 26;
constexpr uint32_t kInternalClockEnable = 1u << 0, kInternalClockStable = 1u << 1;
constexpr uint32_t kCommandComplete = 1u << 0, kErrorSummary = 1u << 15, kCommandTimeout = 1u << 16;
constexpr uint32_t kErrorBits = 0xFFFF0000u;

// UG585 appendix B.21's reset values: 3.3 V, high speed, ADMA2, SDMA, 512-byte blocks; SDHCI 2.0
constexpr uint32_t kCapabilitiesValue = 0x69EC0080u;
constexpr uint32_t kVersionValue = 0x89010000u;
// PRESENT_STATE with the slot empty: card state stable, write protect pin high (not protected), the data lines high
constexpr uint32_t kEmptySlot = (1u << 17) | (1u << 19) | (0xFu << 20) | (1u << 24);

}  // namespace

Sdhci::Sdhci(std::string name) : MmioDevice(std::move(name)) {
    reset();
}

uint32_t Sdhci::read_word(uint32_t offset) const {
    switch (offset) {
        case kPresentState:
            return kEmptySlot;  // no command or data in progress: everything completes at once
        case kClock: {
            const uint32_t v = regs_[kClock / 4];
            return (v & kInternalClockEnable) ? v | kInternalClockStable : v & ~kInternalClockStable;
        }
        case kStatus: {
            const uint32_t v = regs_[kStatus / 4];
            return (v & kErrorBits) ? v | kErrorSummary : v & ~kErrorSummary;
        }
        case kCapabilities:
            return kCapabilitiesValue;
        case kVersion:
            return kVersionValue;
        default:
            return offset < 0x100 ? regs_[offset / 4] : 0;
    }
}

uint32_t Sdhci::read(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u), offset, size);
}

void Sdhci::store(uint32_t offset, uint32_t value, uint32_t mask) {
    regs_[offset / 4] = (regs_[offset / 4] & ~mask) | (value & mask);
}

void Sdhci::software_reset(uint32_t which) {
    if (which & kResetAll) {
        regs_.fill(0);
    }
    if (which & (kResetCmd | kResetAll)) {
        regs_[kStatus / 4] &= ~(kCommandComplete | (0x000Fu << 16));  // the command's status and its errors
    }
    if (which & (kResetDat | kResetAll)) {
        regs_[kStatus / 4] &= ~0x003Eu;  // the transfer's status
    }
}

void Sdhci::write(uint32_t offset, unsigned size, uint32_t value) {
    const uint32_t at = offset & ~3u;
    if (at >= 0x100) {
        return;
    }
    // the bytes written, as a mask over the word
    const uint32_t mask = Word::merge(0, offset, size, 0xFFFFFFFFu);
    const uint32_t v = Word::merge(0, offset, size, value);
    switch (at) {
        case kStatus:
            regs_[at / 4] &= ~(v & mask);  // write one to clear
            break;
        case kClock:
            store(at, v, mask & 0x00FFFFFFu);
            software_reset(v & mask & 0xFF000000u);  // completes at once: the bits read back clear
            break;
        case kCommand:
            store(at, v, mask);
            if (mask & 0xFF000000u) {
                // a command, with nobody in the slot to answer it
                ++commands_;
                regs_[kStatus / 4] |= kCommandTimeout;
            }
            break;
        case kPresentState:
        case kCapabilities:
        case kVersion:
            break;  // read-only
        default:
            store(at, v, mask);
            break;
    }
    update();
}

void Sdhci::update() {
    const uint32_t status = read_word(kStatus) & regs_[kStatusEnable / 4];
    const bool level = (status & regs_[kSignalEnable / 4]) != 0;
    if (level != level_) {
        level_ = level;
        irq.set(level, host ? host->now() : 0);
    }
}

void Sdhci::reset() {
    regs_.fill(0);
    commands_ = 0;
    if (level_) {
        level_ = false;
        irq.set(false, host ? host->now() : 0);
    }
}

void Sdhci::save(std::vector<uint8_t>& out) const {
    for (uint32_t r : regs_) {
        common::put_value(out, r);
    }
    common::put_value(out, commands_);
    common::put_value(out, level_);
}

void Sdhci::load(const uint8_t*& in) {
    for (uint32_t& r : regs_) {
        common::get_value(in, r);
    }
    common::get_value(in, commands_);
    common::get_value(in, level_);
}

}  // namespace sim::zynq7000
