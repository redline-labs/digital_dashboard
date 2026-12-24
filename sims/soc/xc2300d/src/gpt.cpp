#include "xc2300d/gpt.h"

#include <algorithm>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "xc2300d/registers.h"

namespace sim::xc2300d {

namespace {
constexpr uint32_t kKsccfg = 0xFE1C, kCount = 0xFE40, kT5 = 0xFE46, kCaprel = 0xFE4A, kPisel = 0xFE4C, kControl = 0xFF40,
                   kT5con = 0xFF46, kT6con = 0xFF48;
constexpr size_t kT3 = 1;
constexpr uint16_t kRun = 0x0040, kDown = 0x0080, kMode = 0x0038;
// BPS1 (T3CON bits 12 and 11): fGPT over 8, 4, 32, 16
constexpr std::array<uint32_t, 4> kBlockPrescaler = {8, 4, 32, 16};

model_gap::Once<8> gap;
}  // namespace

Gpt::Gpt() : Device("soc.gpt", common::Timing::Timed) {
}

void Gpt::attach(c166::Machine& machine) {
    using c166::Access;
    Device::attach(machine);
    machine.claim_storage(kKsccfg, kKsccfg);
    machine.claim(kCount, kCount + 4, *this, Access::Device, Access::Device);
    machine.claim_storage(kT5, kCaprel);
    machine.claim_storage(kPisel, kPisel);
    machine.claim(kControl, kControl + 4, *this, Access::Plain, Access::Device);
    machine.claim(kT5con, kT6con, *this, Access::Plain, Access::Device);
}

void Gpt::reset() {
    timers_ = {};
}

uint16_t Gpt::count(const Timer& t, uint64_t now) {
    if (t.step == 0) {
        return t.value;
    }
    const auto steps = uint16_t((now - t.base) / t.step);
    return uint16_t(t.down ? t.value - steps : t.value + steps);
}

void Gpt::schedule(Timer& t) {
    const uint64_t steps = t.down ? uint64_t(t.value) + 1 : 0x10000u - t.value;
    t.wraps = t.step == 0 ? kNever : t.base + steps * t.step;
}

uint64_t Gpt::next_event() const {
    return std::min({timers_[0].wraps, timers_[1].wraps, timers_[2].wraps});
}

void Gpt::sync(uint64_t now) {
    for (size_t k = 0; k < timers_.size(); k++) {
        Timer& t = timers_[k];
        while (t.wraps <= now) {
            t.base = t.wraps;
            t.value = t.down ? 0xFFFF : 0;
            schedule(t);
            m().request(kNodeT2 + unsigned(k));
        }
    }
}

uint16_t Gpt::read(uint32_t address) {
    return address < kT5 ? count(timers_[(address - kCount) / 2], m().now()) : reg(address);
}

uint16_t Gpt::peek(uint32_t address) {
    return read(address);
}

void Gpt::control(size_t index, uint64_t now) {
    Timer& t = timers_[index];
    const uint16_t con = reg(kControl + uint32_t(2 * index));
    t.value = count(t, now);
    t.base = now;
    t.down = (con & kDown) != 0;
    const bool timer_mode = (con & kMode) == 0;
    if ((con & kRun) != 0 && !timer_mode) {
        model_gap::warn(gap, index, "xc2300d: GPT12 T{} in mode {}, only timer mode is modelled", index + 2,
                        (con & kMode) >> 3);
    }
    const uint32_t block = kBlockPrescaler[(reg(kControl + 2) >> 11) & 3u];
    t.step = (con & kRun) != 0 && timer_mode ? block << (con & 7) : 0;
    schedule(t);
}

void Gpt::write(uint32_t address, uint16_t value, uint16_t mask) {
    (void)mask;  // SFRs
    const uint64_t now = m().now();
    if (address >= kT5con) {
        set_reg(address, value);
        if ((value & kRun) != 0) {
            model_gap::warn(gap, 4 + (address - kT5con) / 2, "xc2300d: GPT12 T{} started, GPT2 is not modelled",
                            5 + (address - kT5con) / 2);
        }
        return;
    }
    if (address >= kControl) {
        const size_t index = (address - kControl) / 2;
        set_reg(address, value);
        control(index, now);
        if (index == kT3) {  // the block prescaler is the auxiliary timers' too
            control(0, now);
            control(2, now);
        }
        return;
    }
    // The prescaler goes on running under a write to the count.
    Timer& t = timers_[(address - kCount) / 2];
    if (t.step != 0) {
        t.base += (now - t.base) / t.step * t.step;
    }
    t.value = value;
    schedule(t);
}

void Gpt::save(std::vector<uint8_t>& out) const {
    common::put_value(out, timers_);
}

void Gpt::load(const uint8_t*& in) {
    common::get_value(in, timers_);
}

}  // namespace sim::xc2300d
