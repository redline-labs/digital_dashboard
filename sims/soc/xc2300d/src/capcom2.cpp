#include "xc2300d/capcom2.h"

#include <algorithm>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "xc2300d/registers.h"

namespace sim::xc2300d {

namespace {
constexpr uint32_t kCount = 0xF050, kReload = 0xF054, kIoc = 0xF066, kKsccfg = 0xFE24, kSem = 0xFE28, kSee = 0xFE2A,
                   kChannel = 0xFE60, kTcon = 0xFF20, kMode = 0xFF22, kDrm = 0xFF2A, kOut = 0xFF2C;
constexpr unsigned kFirstChannel = 16;
constexpr uint16_t kNonStaggered = 0x0004;
model_gap::Once<20> gap;
}  // namespace

Capcom2::Capcom2() : Device("soc.capcom2", common::Timing::Timed) {
}

void Capcom2::attach(c166::Machine& machine) {
    using c166::Access;
    Device::attach(machine);
    machine.claim(kCount, kCount + 2, *this, Access::Device, Access::Device);
    machine.claim_storage(kReload, kReload + 2);
    machine.claim(kIoc, kIoc, *this, Access::Plain, Access::Device);
    machine.claim_storage(kKsccfg, kKsccfg);
    machine.claim_storage(kSem, kSee);
    machine.claim_storage(kChannel, kChannel + 30);
    machine.claim(kTcon, kTcon, *this, Access::Plain, Access::Device);
    machine.claim(kMode, kMode + 6, *this, Access::Plain, Access::Device);
    machine.claim_storage(kDrm, kOut);
}

void Capcom2::reset() {
    timers_ = {};
}

uint16_t Capcom2::count(const Timer& t, uint64_t now) {
    return t.step == 0 ? t.value : uint16_t(t.value + (now - t.base) / t.step);
}

void Capcom2::schedule(Timer& t) {
    t.wraps = t.step == 0 ? kNever : t.base + uint64_t(0x10000u - t.value) * t.step;
}

uint64_t Capcom2::next_event() const {
    return std::min(timers_[0].wraps, timers_[1].wraps);
}

void Capcom2::sync(uint64_t now) {
    for (uint32_t k = 0; k < timers_.size(); k++) {
        Timer& t = timers_[k];
        while (t.wraps <= now) {
            t.base = t.wraps;
            t.value = reg(kReload + 2 * k);
            schedule(t);
            m().request(kNodeT7 + k);
        }
    }
}

void Capcom2::edge(unsigned channel, bool rising) {
    const unsigned index = channel - kFirstChannel;
    if (index >= 16) {
        return;
    }
    const unsigned field = reg(kMode + 2 * (index / 4)) >> (4 * (index % 4)) & 0xF;
    const unsigned mode = field & 7;
    if (mode >= 4 || (mode & (rising ? 1u : 2u)) == 0) {
        return;
    }
    sync(m().now());
    set_reg(kChannel + 2 * index, count(timers_[field >> 3], m().now()));
    m().request(kNodeCc16 + index);
}

uint16_t Capcom2::read(uint32_t address) {
    return count(timers_[(address - kCount) / 2], m().now());
}

uint16_t Capcom2::peek(uint32_t address) {
    return address <= kCount + 2 ? read(address) : reg(address);
}

void Capcom2::write(uint32_t address, uint16_t value, uint16_t mask) {
    (void)mask;  // SFRs and ESFRs
    const uint64_t now = m().now();
    if (address <= kCount + 2) {
        Timer& t = timers_[(address - kCount) / 2];
        t.value = value;
        t.base = now;
        schedule(t);
        return;
    }
    set_reg(address, value);
    if (address >= kMode) {
        for (unsigned k = 0; k < 4; k++) {
            if ((value >> (4 * k) & 7) >= 4) {
                const unsigned channel = kFirstChannel + 4 * ((address - kMode) / 2) + k;
                model_gap::warn(gap, channel - kFirstChannel, "xc2300d: CAPCOM2 channel {} in a compare mode", channel);
            }
        }
        return;
    }
    const uint16_t con = reg(kTcon);
    const unsigned extra = (reg(kIoc) & kNonStaggered) != 0 ? 0 : 3;
    for (unsigned k = 0; k < 2; k++) {
        const unsigned field = con >> (8 * k) & 0xFF;
        const bool run = (field & 0x40) != 0;
        if (run && (field & 0x38) != 0) {
            model_gap::warn(gap, 16 + k, "xc2300d: CAPCOM2 T{} in counter mode or started by a pin", 7 + k);
        }
        Timer& t = timers_[k];
        t.value = count(t, now);
        t.base = now;
        t.step = run && (field & 0x08) == 0 ? 1u << ((field & 7) + extra) : 0;
        schedule(t);
    }
}

void Capcom2::save(std::vector<uint8_t>& out) const {
    common::put_value(out, timers_);
}

void Capcom2::load(const uint8_t*& in) {
    common::get_value(in, timers_);
}

}  // namespace sim::xc2300d
