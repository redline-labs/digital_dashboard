#include "mc9s12p/atd.h"

#include <algorithm>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "hcs12/machine.h"

namespace sim::mc9s12p {

namespace {

constexpr uint16_t kCtl0 = 0x00;
constexpr uint16_t kCtl1 = 0x01;
constexpr uint16_t kCtl2 = 0x02;
constexpr uint16_t kCtl3 = 0x03;
constexpr uint16_t kCtl4 = 0x04;
constexpr uint16_t kCtl5 = 0x05;
constexpr uint16_t kStat0 = 0x06;
constexpr uint16_t kCmpe = 0x08;
constexpr uint16_t kStat2 = 0x0A;
constexpr uint16_t kDien = 0x0C;
constexpr uint16_t kCmpht = 0x0E;
constexpr uint16_t kDr0 = 0x10;

constexpr hcs12::DeviceRegister kRegisters[] = {
    {"CTL0", kCtl0},   {"CTL1", kCtl1},     {"CTL2", kCtl2},     {"CTL3", kCtl3},   {"CTL4", kCtl4},   {"CTL5", kCtl5},   {"STAT0", kStat0},
    {"CMPE", kCmpe, 2}, {"STAT2", kStat2, 2}, {"DIEN", kDien, 2}, {"DR0", 0x10, 2}, {"DR1", 0x12, 2}, {"DR2", 0x14, 2}, {"DR3", 0x16, 2},
    {"DR4", 0x18, 2},  {"DR5", 0x1A, 2},    {"DR6", 0x1C, 2},    {"DR7", 0x1E, 2},  {"DR8", 0x20, 2},  {"DR9", 0x22, 2}};

// CTL2
constexpr uint8_t kAffc = 0x40;
constexpr uint8_t kEtrige = 0x04;
constexpr uint8_t kAscie = 0x02;
constexpr uint8_t kAcmpie = 0x01;
// CTL3
constexpr uint8_t kDjm = 0x80;
constexpr uint8_t kFifo = 0x04;
// CTL5
constexpr uint8_t kSc = 0x40;
constexpr uint8_t kScan = 0x20;
constexpr uint8_t kMult = 0x10;
// STAT0
constexpr uint8_t kScf = 0x80;
constexpr uint8_t kFifor = 0x10;

model_gap::Once<1> external_trigger;
model_gap::Once<16> special_channel;

}  // namespace

uint16_t atd_code(double volts, double vrh, int bits) {
    const double full = double(1u << bits);
    const double code = volts / vrh * full + (bits == 12 ? 0.0 : 0.5);
    return uint16_t(std::clamp(code + 1e-9, 0.0, full - 1));
}

std::span<const hcs12::DeviceRegister> Atd::registers() const {
    return kRegisters;
}

int Atd::bits() const {
    switch (regs_[kCtl1] >> 5 & 3) {
        case 0: return 8;
        case 1: return 10;
        default: return 12;
    }
}

uint32_t Atd::sequence_length() const {
    const uint32_t length = regs_[kCtl3] >> 3 & 0x0F;
    return length == 0 || length > kChannels ? uint32_t{kChannels} : length;
}

uint64_t Atd::conversion_ticks() const {
    constexpr std::array<uint32_t, 8> kSample{4, 6, 8, 10, 12, 16, 20, 24};
    const uint8_t ctl4 = regs_[kCtl4];
    const uint32_t resolving = bits() == 12 ? 16 : bits() == 10 ? 15 : 13;
    const uint32_t discharge = (regs_[kCtl1] & 0x10) != 0 ? 2 : 0;
    const uint64_t clocks = kSample[ctl4 >> 5] + resolving + discharge;
    return clocks * 2 * ((ctl4 & 0x1Fu) + 1) * m->ticks_per_cycle();
}

void Atd::abort() {
    done_ = kNever;
    index_ = 0;
    slot_ = 0;
    regs_[kStat0] &= uint8_t(~kFifor);
}

void Atd::start(uint64_t now) {
    abort();
    complete_ = 0;
    regs_[kStat0] = 0;
    if ((regs_[kCtl2] & kEtrige) != 0) {
        model_gap::warn(external_trigger, "atd: a conversion waits for the external trigger, which is not modelled");
        return;
    }
    channel_ = std::min<uint32_t>(regs_[kCtl5] & 0x0F, kChannels - 1);
    done_ = now + conversion_ticks();
}

uint16_t Atd::convert() const {
    double v = 0;
    if ((regs_[kCtl5] & kSc) != 0) {
        switch (regs_[kCtl5] & 0x0F) {
            case 4: v = vrh_; break;
            case 5: v = 0; break;
            case 6: v = vrh_ / 2; break;
            default:
                model_gap::warn(special_channel, regs_[kCtl5] & 0x0F, "atd: special channel {} is not modelled: it reads 0",
                                regs_[kCtl5] & 0x0F);
                break;
        }
    } else if (volts) {
        v = volts(channel_);
    }
    const uint16_t code = atd_code(v, vrh_, bits());
    return (regs_[kCtl3] & kDjm) != 0 ? code : uint16_t(code << (12 - bits()));
}

void Atd::finish_conversion() {
    const uint16_t code = convert();
    const uint16_t bit = uint16_t(1u << slot_);
    const bool fifo = (regs_[kCtl3] & kFifo) != 0;
    const bool compares = !fifo && ((uint32_t{regs_[kCmpe]} << 8 | regs_[kCmpe + 1]) & bit) != 0;
    conversions_++;
    if (compares) {
        const bool higher_than = ((uint32_t{regs_[kCmpht]} << 8 | regs_[kCmpht + 1]) & bit) != 0;
        if ((code > results_[slot_]) == higher_than) {
            complete_ |= bit;
        }
    } else {
        if ((complete_ & bit) != 0) {
            regs_[kStat0] |= kFifor;
        }
        results_[slot_] = code;
        complete_ |= bit;
    }

    slot_ = (slot_ + 1) % kChannels;
    if ((regs_[kCtl5] & (kMult | kSc)) == kMult) {
        const uint32_t wrap = std::min<uint32_t>(regs_[kCtl0] & 0x0F, kChannels - 1);
        channel_ = channel_ == wrap || channel_ == kChannels - 1 ? 0 : channel_ + 1;
    }
    if (++index_ < sequence_length()) {
        done_ += conversion_ticks();
        return;
    }
    regs_[kStat0] |= kScf;
    index_ = 0;
    if (!fifo) {
        slot_ = 0;
    }
    if ((regs_[kCtl5] & kScan) != 0) {
        channel_ = std::min<uint32_t>(regs_[kCtl5] & 0x0F, kChannels - 1);
        done_ += conversion_ticks();
    } else {
        done_ = kNever;
    }
}

void Atd::sync(uint64_t now) {
    if (now < done_) {
        return;
    }
    while (now >= done_) {
        finish_conversion();
    }
    update_irqs(now);
}

void Atd::bus_clock_changed(uint64_t now) {
    if (done_ != kNever) {
        done_ = now + conversion_ticks();
    }
}

void Atd::update_irqs(uint64_t now) {
    const uint32_t compared = (uint32_t{regs_[kCmpe]} << 8 | regs_[kCmpe + 1]) & complete_;
    sequence_irq.set((regs_[kStat0] & kScf) != 0 && (regs_[kCtl2] & kAscie) != 0, now);
    compare_irq.set(compared != 0 && (regs_[kCtl2] & kAcmpie) != 0 && (regs_[kCtl3] & kFifo) == 0, now);
}

void Atd::reset() {
    regs_.fill(0);
    regs_[kCtl0] = 0x0F;
    regs_[kCtl1] = 0x2F;
    regs_[kCtl3] = 0x20;
    regs_[kCtl4] = 0x05;
    results_.fill(0);
    complete_ = 0;
    channel_ = 0;
    abort();
    update_irqs(m->now());
}

uint8_t Atd::peek(uint16_t offset) {
    if (offset >= kDr0 && offset < kDr0 + 2 * kChannels) {
        const uint16_t value = results_[(offset - kDr0) / 2u];
        return uint8_t((offset & 1) == 0 ? value >> 8 : value & 0xFF);
    }
    switch (offset) {
        case kStat0: return uint8_t(regs_[kStat0] | slot_);
        case kStat2: return uint8_t(complete_ >> 8);
        case kStat2 + 1: return uint8_t(complete_ & 0xFF);
        default: return offset < regs_.size() ? regs_[offset] : uint8_t{0};
    }
}

uint8_t Atd::read(uint16_t offset) {
    const uint8_t value = peek(offset);
    if (offset >= kDr0 && offset < kDr0 + 2 * kChannels && (regs_[kCtl2] & kAffc) != 0) {
        const size_t n = (offset - kDr0) / 2u;
        const bool compares = (uint32_t{regs_[kCmpe]} << 8 | regs_[kCmpe + 1]) >> n & 1;
        const auto complete = uint16_t(compares ? complete_ : complete_ & ~(1u << n));
        // (the second byte of a result finds the flags clear already)
        if (complete != complete_ || (regs_[kStat0] & kScf) != 0) {
            complete_ = complete;
            regs_[kStat0] &= uint8_t(~kScf);
            update_irqs(m->now());
        }
    }
    return value;
}

void Atd::write(uint16_t offset, uint8_t value) {
    const uint64_t now = m->now();
    if (offset >= kDr0 && offset < kDr0 + 2 * kChannels) {
        const size_t n = (offset - kDr0) / 2u;
        uint16_t& r = results_[n];
        r = uint16_t((offset & 1) == 0 ? (value & 0x0F) << 8 | (r & 0xFF) : (r & 0xFF00) | value);
        if ((regs_[kCtl2] & kAffc) != 0 && ((uint32_t{regs_[kCmpe]} << 8 | regs_[kCmpe + 1]) >> n & 1) != 0) {
            complete_ = uint16_t(complete_ & ~(1u << n));
        }
        update_irqs(now);
        return;
    }
    switch (offset) {
        case kCtl0: regs_[offset] = value & 0x0F; abort(); break;
        case kCtl1:
        case kCtl3:
        case kCtl4: regs_[offset] = value; abort(); break;
        case kCtl2: regs_[offset] = value & 0x7F; abort(); break;
        case kCtl5: regs_[offset] = value & 0x7F; start(now); break;
        case kStat0: regs_[kStat0] = uint8_t(regs_[kStat0] & ~value); break;
        case kStat2:
        case kStat2 + 1:
            if ((regs_[kCtl2] & kAffc) == 0) {
                complete_ = uint16_t(complete_ & ~(offset == kStat2 ? value << 8 : value));
            }
            break;
        case kCmpe:
        case kCmpht: regs_[offset] = value & 0x03; abort(); break;
        case kCmpe + 1:
        case kCmpht + 1: regs_[offset] = value; abort(); break;
        case kDien: regs_[offset] = value & 0x03; break;
        case kDien + 1: regs_[offset] = value; break;
        default: break;
    }
    update_irqs(now);
}

void Atd::save(std::vector<uint8_t>& out) const {
    common::put_value(out, regs_);
    common::put_value(out, results_);
    common::put_value(out, complete_);
    common::put_value(out, index_);
    common::put_value(out, slot_);
    common::put_value(out, channel_);
    common::put_value(out, done_);
    common::put_value(out, conversions_);
}

void Atd::load(const uint8_t*& in) {
    common::get_value(in, regs_);
    common::get_value(in, results_);
    common::get_value(in, complete_);
    common::get_value(in, index_);
    common::get_value(in, slot_);
    common::get_value(in, channel_);
    common::get_value(in, done_);
    common::get_value(in, conversions_);
}

}  // namespace sim::mc9s12p
