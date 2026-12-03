#include "zynq7000/slcr.h"

#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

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
