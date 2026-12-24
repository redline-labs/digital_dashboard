#include "xc2300d/ccu6.h"

#include <algorithm>

#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::xc2300d {

namespace {
constexpr uint32_t kKscfg = 0x00, kPisell = 0x04, kId = 0x08, kKscsr = 0x0E, kT12 = 0x10, kT12pr = 0x12,
                   kT12dtc = 0x14, kCc60r = 0x18, kCc62r = 0x1C, kCc60sr = 0x20, kCc62sr = 0x24, kTctr4 = 0x26, kCmpstat = 0x28,
                   kCmpmodif = 0x2A, kTctr0 = 0x2C, kTctr2 = 0x2E, kT13 = 0x30, kT13pr = 0x32, kCc63r = 0x34, kCc63sr = 0x36,
                   kModctr = 0x40, kT12msel = 0x46, kMcmouts = 0x4A, kMcmctr = 0x4E, kIs = 0x50, kIss = 0x52, kIsr = 0x54,
                   kInp = 0x56, kIen = 0x58;
constexpr uint16_t kCentreAligned = 0x0080;

model_gap::Once<4> gap;

// By IS flag: where INP has its line's number.
constexpr unsigned pointer_shift(unsigned flag) {
    if (flag < 6) {
        return flag / 2 * 2;
    }
    if (flag < 8) {
        return 10;
    }
    if (flag < 10) {
        return 12;
    }
    return flag == 12 || flag == 15 ? 6 : 8;
}
}  // namespace

Ccu6::Ccu6(std::string name, uint32_t base, unsigned first_node)
    : Device(std::move(name), common::Timing::Timed), base_(base), first_node_(first_node) {
}

void Ccu6::attach(c166::Machine& machine) {
    using c166::Access;
    Device::attach(machine);
    const auto storage = [&](uint32_t first, uint32_t last) { machine.claim_storage(base_ + first, base_ + last); };
    const auto device = [&](uint32_t first, uint32_t last, Access on_read) {
        machine.claim(base_ + first, base_ + last, *this, on_read, Access::Device);
    };
    storage(kKscfg, kKscfg);
    storage(kPisell, kId);
    storage(kKscsr, kKscsr);
    device(kT12, kT12, Access::Device);
    device(kT12pr, kT12pr, Access::Device);
    storage(kT12dtc, kT12dtc);
    device(kCc60r, kCc62r, Access::Device);
    device(kCc60sr, kCc62sr, Access::Plain);
    device(kTctr4, kTctr4, Access::Plain);
    device(kCmpstat, kCmpstat, Access::Device);
    device(kCmpmodif, kCmpmodif, Access::Plain);
    device(kTctr0, kTctr0, Access::Device);
    device(kTctr2, kTctr2, Access::Plain);
    device(kT13, kT13pr, Access::Device);
    device(kCc63r, kCc63r, Access::Device);
    device(kCc63sr, kCc63sr, Access::Plain);
    storage(kModctr, kModctr + 4);
    device(kT12msel, kT12msel, Access::Plain);
    storage(kMcmouts, kMcmctr);
    device(kIs, kIs, Access::Device);
    device(kIss, kIsr, Access::Plain);
    storage(kInp, kInp);
    device(kIen, kIen, Access::Plain);
}

void Ccu6::reset() {
    timers_ = {};
    next_ = {kNever, kNever};
    set_reg(base_ + kInp, 0x3940);
    set_reg(base_ + kId, 0x5401);
}

unsigned Ccu6::compare_flag(size_t timer, size_t channel) const {
    return timer == 0 ? unsigned(2 * channel) : 8;
}

bool Ccu6::compares(size_t timer, size_t channel) const {
    if (timer == 1) {
        return true;
    }
    const unsigned mode = at(kT12msel) >> (4 * channel) & 0xF;
    return mode >= 1 && mode <= 3;
}

void Ccu6::raise(unsigned flag) {
    set_reg(base_ + kIs, uint16_t(at(kIs) | (1u << flag)));
    if ((at(kIen) >> flag & 1) != 0) {
        m().request(first_node_ + (at(kInp) >> pointer_shift(flag) & 3u));
    }
}

void Ccu6::take_shadows(size_t timer) {
    Timer& t = timers_[timer];
    t.transfer = false;
    t.period = t.period_shadow;
    for (size_t k = 0; k < channels(timer); k++) {
        t.compare[k] = at(timer == 0 ? uint32_t(kCc60sr + 2 * k) : kCc63sr);
    }
}

void Ccu6::advance(size_t timer, uint64_t now) {
    Timer& t = timers_[timer];
    if (!t.running) {
        t.base = now;
        return;
    }
    uint64_t ticks = (now - t.base) >> t.prescaler;
    t.base += ticks << t.prescaler;
    // Whole periods in which nothing changes set the same flags as one of them.
    if (!t.transfer && !t.single_shot && ticks > 3ull * t.length()) {
        ticks = ticks % t.length() + t.length();
    }
    while (ticks != 0 && t.running) {
        const uint32_t length = t.length();
        const uint64_t steps = std::min<uint64_t>(ticks, length - t.value);
        const uint32_t reached = uint32_t(t.value + steps);  // `length`: the count is 0 again
        const auto passed = [&](uint32_t position) {
            return position == 0 ? reached == length : position > t.value && position <= reached && position < length;
        };
        for (size_t k = 0; k < channels(timer); k++) {
            if (passed(t.compare[k]) && compares(timer, k)) {
                raise(compare_flag(timer, k));
            }
        }
        if (passed(t.period) && t.period != 0) {
            raise(period_flag(timer));
        }
        t.value = uint16_t(reached == length ? 0 : reached);
        ticks -= steps;
        if (reached == length) {
            if (t.transfer) {
                take_shadows(timer);
            }
            if (t.single_shot) {
                t.running = false;
                ticks = 0;
            }
        }
    }
}

uint64_t Ccu6::next_of(size_t timer) const {
    const Timer& t = timers_[timer];
    if (!t.running) {
        return kNever;
    }
    const uint32_t length = t.length();
    uint32_t ticks = ~0u;
    const auto want = [&](uint32_t position) {
        if (position < length) {
            ticks = std::min(ticks, position > t.value ? position - t.value : position + length - t.value);
        }
    };
    const uint16_t enabled = at(kIen);
    for (size_t k = 0; k < channels(timer); k++) {
        if ((enabled >> compare_flag(timer, k) & 1) != 0 && compares(timer, k)) {
            want(t.compare[k]);
        }
    }
    if ((enabled >> period_flag(timer) & 1) != 0) {
        want(t.period);
    }
    if (t.transfer || t.single_shot) {
        want(0);
    }
    return ticks == ~0u ? kNever : t.base + (uint64_t(ticks) << t.prescaler);
}

void Ccu6::schedule() {
    next_ = {next_of(0), next_of(1)};
}

uint64_t Ccu6::next_event() const {
    return std::min(next_[0], next_[1]);
}

void Ccu6::sync(uint64_t now) {
    // (flags nobody waits for are found when the registers are read)
    for (size_t k = 0; k < next_.size(); k++) {
        if (next_[k] <= now) {
            advance(k, now);
            next_[k] = next_of(k);
        }
    }
}

void Ccu6::publish() {
    const Timer& t12 = timers_[0];
    const Timer& t13 = timers_[1];
    set_reg(base_ + kT12, t12.value);
    set_reg(base_ + kT13, t13.value);
    set_reg(base_ + kT12pr, t12.period);
    set_reg(base_ + kT13pr, t13.period);
    for (uint32_t k = 0; k < 3; k++) {
        set_reg(base_ + kCc60r + 2 * k, t12.compare[k]);
    }
    set_reg(base_ + kCc63r, t13.compare[0]);
    const auto state = [](const Timer& t, unsigned run) {
        return (t.running ? 1u << run : 0u) | (t.transfer ? 2u << run : 0u);
    };
    set_reg(base_ + kTctr0, uint16_t((at(kTctr0) & ~0x3070) | state(t12, 4) | state(t13, 12)));
    unsigned states = at(kCmpstat) & 0xFF00;
    for (unsigned k = 0; k < 3; k++) {
        states |= t12.value >= t12.compare[k] ? 1u << k : 0u;
    }
    states |= t13.value >= t13.compare[0] ? 1u << 6 : 0u;
    set_reg(base_ + kCmpstat, uint16_t(states));
}

uint16_t Ccu6::read(uint32_t address) {
    const uint64_t now = m().now();
    advance(0, now);
    advance(1, now);
    schedule();
    if (address != base_ + kIs) {
        publish();
    }
    return reg(address);
}

uint16_t Ccu6::peek(uint32_t address) {
    return read(address);
}

void Ccu6::write_run(uint16_t value) {
    for (size_t k = 0; k < 2; k++) {
        Timer& t = timers_[k];
        const unsigned bits = value >> (8 * k) & 0xFF;
        const bool start = (bits & 0x02) != 0;
        const bool stop = (bits & 0x01) != 0;
        if ((bits & 0x04) != 0) {
            t.value = 0;
        }
        if ((bits & 0xC0) == 0x40) {
            t.transfer = true;
        } else if ((bits & 0xC0) == 0x80) {
            t.transfer = false;
        }
        if (start != stop) {
            t.running = start;
        }
        if (t.transfer && (!t.running || (t.value == 0 && t.period == 0))) {
            take_shadows(k);  // a stopped timer has no period to wait for
        }
    }
}

void Ccu6::write(uint32_t address, uint16_t value, uint16_t mask) {
    const uint32_t offset = address - base_;
    const uint64_t now = m().now();
    advance(0, now);
    advance(1, now);
    switch (offset) {
        case kT12: case kT13: {
            Timer& t = timers_[offset == kT12 ? 0 : 1];
            if (!t.running) {
                t.value = value;
            }
            break;
        }
        case kT12pr: case kT13pr: {
            Timer& t = timers_[offset == kT12pr ? 0 : 1];
            t.period_shadow = value;
            break;
        }
        case kTctr4:
            write_run(value);
            break;
        case kTctr0:
            value = merged(address, value, mask);
            if ((value & kCentreAligned) != 0) {
                model_gap::warn(gap, 0, "xc2300d: {}: T12 centre-aligned, counted edge-aligned", name());
            }
            set_reg(address, value);
            for (unsigned k = 0; k < 2; k++) {
                const unsigned bits = value >> (8 * k) & 0xF;
                timers_[k].prescaler = (bits & 7) + ((bits & 8) != 0 ? 8 : 0);
            }
            break;
        case kTctr2:
            value = merged(address, value, mask);
            set_reg(address, value);
            timers_[0].single_shot = (value & 1) != 0;
            timers_[1].single_shot = (value & 2) != 0;
            if ((value & 0x1C) != 0 || (value & 0x0F00) != 0) {
                model_gap::warn(gap, 1, "xc2300d: {}: a timer started by an event (TCTR2 = {:04X})", name(), value);
            }
            break;
        case kT12msel:
            value = merged(address, value, mask);
            set_reg(address, value);
            for (unsigned k = 0; k < 3; k++) {
                if ((value >> (4 * k) & 0xF) > 3) {
                    model_gap::warn(gap, 2, "xc2300d: {}: T12MSEL = {:04X}: only compare mode is modelled", name(), value);
                }
            }
            break;
        case kIss:
            for (unsigned flag = 0; flag < 16; flag++) {
                if ((value >> flag & 1) != 0 && flag != 11) {
                    raise(flag);
                }
            }
            break;
        case kIsr:
            set_reg(base_ + kIs, uint16_t(at(kIs) & ~value));
            break;
        case kCmpmodif:
            model_gap::warn(gap, 3, "xc2300d: {}: compare states set by software", name());
            break;
        case kIs: case kCmpstat: case kCc63r:
            break;  // read only (CMPSTAT's passive state selects are the board's concern)
        default:
            if (offset < kCc60r || offset > kCc62r) {
                set_reg(address, merged(address, value, mask));
            }
            break;
    }
    schedule();
}

double Ccu6::duty(size_t channel) const {
    const Timer& t = timers_[0];
    const double length = double(t.period) + 1;
    return t.running && t.compare.at(channel) < length ? (length - t.compare.at(channel)) / length : 0;
}

double Ccu6::duty13() const {
    const Timer& t = timers_[1];
    const double length = double(t.period) + 1;
    return t.running && t.compare[0] < length ? (length - t.compare[0]) / length : 0;
}

double Ccu6::frequency() const {
    const Timer& t = timers_[0];
    return t.running ? double(m().cfg.clock_hz) / (double(1u << t.prescaler) * (double(t.period) + 1)) : 0;
}

void Ccu6::save(std::vector<uint8_t>& out) const {
    common::put_value(out, timers_);
    common::put_value(out, next_);
}

void Ccu6::load(const uint8_t*& in) {
    common::get_value(in, timers_);
    common::get_value(in, next_);
}

}  // namespace sim::xc2300d
