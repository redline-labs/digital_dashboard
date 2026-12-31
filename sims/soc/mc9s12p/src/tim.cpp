#include "mc9s12p/tim.h"

#include <algorithm>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "hcs12/machine.h"

namespace sim::mc9s12p {

namespace {

constexpr uint16_t kTios = 0x00;
constexpr uint16_t kCforc = 0x01;
constexpr uint16_t kTcnt = 0x04;
constexpr uint16_t kTscr1 = 0x06;
constexpr uint16_t kTtov = 0x07;
constexpr uint16_t kTctl1 = 0x08;
constexpr uint16_t kTctl2 = 0x09;
constexpr uint16_t kTctl3 = 0x0A;
constexpr uint16_t kTctl4 = 0x0B;
constexpr uint16_t kTie = 0x0C;
constexpr uint16_t kTscr2 = 0x0D;
constexpr uint16_t kTflg1 = 0x0E;
constexpr uint16_t kTflg2 = 0x0F;
constexpr uint16_t kTc0 = 0x10;
constexpr uint16_t kPactl = 0x20;
constexpr uint16_t kPtpsr = 0x2E;

constexpr hcs12::DeviceRegister kRegisters[] = {
    {"TIOS", kTios}, {"TCNT", kTcnt, 2}, {"TSCR1", kTscr1}, {"TIE", kTie},      {"TSCR2", kTscr2},  {"TFLG1", kTflg1}, {"TFLG2", kTflg2},
    {"TC0", 0x10, 2}, {"TC1", 0x12, 2},  {"TC2", 0x14, 2},  {"TC3", 0x16, 2},   {"TC4", 0x18, 2},   {"TC5", 0x1A, 2},  {"TC6", 0x1C, 2},
    {"TC7", 0x1E, 2}, {"PACTL", kPactl}, {"PTPSR", kPtpsr}};

constexpr uint8_t kTen = 0x80;
constexpr uint8_t kTffca = 0x10;
constexpr uint8_t kPrnt = 0x08;
constexpr uint8_t kToi = 0x80;
constexpr uint8_t kTcre = 0x08;
constexpr uint8_t kTof = 0x80;

model_gap::Once<0x30> stored;

}  // namespace

std::span<const hcs12::DeviceRegister> Tim::registers() const {
    return kRegisters;
}

bool Tim::running() const {
    return (regs_[kTscr1] & kTen) != 0;
}

bool Tim::compares(size_t channel) const {
    return (regs_[kTios] >> channel & 1) != 0;
}

uint32_t Tim::top() const {
    return (regs_[kTscr2] & kTcre) != 0 && compares(7) ? compare_[7] : 0xFFFF;
}

uint64_t Tim::ticks_per_count() const {
    const uint32_t prescaler = (regs_[kTscr1] & kPrnt) != 0 ? regs_[kPtpsr] + 1u : 1u << (regs_[kTscr2] & 7);
    return uint64_t{prescaler} * m->ticks_per_cycle();
}

uint64_t Tim::counts_to_wrap() const {
    // above channel 7's value the counter goes on to its end
    return (count_ > top() ? 0x1'0000u : top() + 1) - count_;
}

uint64_t Tim::counts_to_match(size_t channel) const {
    const uint32_t value = compare_[channel];
    const uint32_t end = count_ > top() ? 0xFFFF : top();
    if (value > count_ && value <= end) {
        return value - count_;
    }
    return value <= top() ? counts_to_wrap() + value : kNever;
}

uint64_t Tim::find_event() const {
    if (!running()) {
        return kNever;
    }
    uint64_t counts = kNever;
    for (size_t k = 0; k < kChannels; k++) {
        if (compares(k) && (regs_[kTie] & ~regs_[kTflg1]) >> k & 1) {
            counts = std::min(counts, counts_to_match(k));
        }
    }
    if ((regs_[kTscr2] & kToi) != 0 && (regs_[kTflg2] & kTof) == 0 && (count_ > top() || top() == 0xFFFF)) {
        counts = std::min(counts, counts_to_wrap());
    }
    return counts == kNever ? kNever : base_ + counts * ticks_per_count();
}

void Tim::sync(uint64_t now) {
    if (!running()) {
        base_ = now;
        return;
    }
    const uint64_t per_count = ticks_per_count();
    const uint64_t counts = (now - base_) / per_count;
    if (counts == 0) {
        return;
    }
    for (size_t k = 0; k < kChannels; k++) {
        if (compares(k) && counts_to_match(k) <= counts) {
            regs_[kTflg1] |= uint8_t(1u << k);
        }
    }
    const uint64_t to_wrap = counts_to_wrap();
    // A reset by channel 7 is no overflow, not even one from $FFFF.
    const bool overflows = count_ > top() || (top() == 0xFFFF && (regs_[kTscr2] & kTcre) == 0);
    if (counts >= to_wrap) {
        if (overflows) {
            regs_[kTflg2] |= kTof;
        }
        count_ = uint16_t((counts - to_wrap) % (top() + 1));
    } else {
        count_ = uint16_t(count_ + counts);
    }
    base_ += counts * per_count;
    update(now);
}

void Tim::update(uint64_t now) {
    const uint8_t on = regs_[kTflg1] & regs_[kTie];
    for (size_t k = 0; k < kChannels; k++) {
        channel_irq[k].set((on >> k & 1) != 0, now);
    }
    overflow_irq.set((regs_[kTflg2] & kTof) != 0 && (regs_[kTscr2] & kToi) != 0, now);
    event_ = find_event();
}

void Tim::bus_clock_changed(uint64_t now) {
    base_ = now;  // (synced to now at the old rate; what was left of a count is lost)
    event_ = find_event();
}

void Tim::set_input(size_t channel, bool level) {
    const uint8_t bit = uint8_t(1u << channel);
    const bool was = (inputs_ & bit) != 0;
    inputs_ = uint8_t(level ? inputs_ | bit : inputs_ & ~bit);
    if (was == level || compares(channel) || !running()) {
        return;
    }
    const uint64_t now = m->now();
    sync(now);
    const uint8_t control = regs_[channel >= 4 ? kTctl3 : kTctl4];
    const uint32_t edges = control >> (2 * (channel & 3)) & 3;
    if ((edges & (level ? 1u : 2u)) != 0) {
        compare_[channel] = count_;
        regs_[kTflg1] |= bit;
        update(now);
    }
}

void Tim::reset() {
    regs_.fill(0);
    compare_.fill(0);
    count_ = 0;
    base_ = m->now();
    update(base_);
}

uint8_t Tim::peek(uint16_t offset) {
    if (offset == kTcnt || offset == kTcnt + 1) {
        return uint8_t(offset == kTcnt ? count_ >> 8 : count_ & 0xFF);
    }
    if (offset >= kTc0 && offset < kTc0 + 2 * kChannels) {
        const uint16_t value = compare_[(offset - kTc0) / 2u];
        return uint8_t((offset & 1) == 0 ? value >> 8 : value & 0xFF);
    }
    return offset < regs_.size() ? regs_[offset] : uint8_t{0};
}

uint8_t Tim::read(uint16_t offset) {
    const uint8_t value = peek(offset);
    if ((regs_[kTscr1] & kTffca) != 0) {
        if (offset == kTcnt || offset == kTcnt + 1) {
            regs_[kTflg2] = 0;
        } else if (offset >= kTc0 && offset < kTc0 + 2 * kChannels) {
            const size_t channel = (offset - kTc0) / 2u;
            if (!compares(channel)) {
                regs_[kTflg1] &= uint8_t(~(1u << channel));
            }
        }
        update(m->now());
    }
    return value;
}

void Tim::write(uint16_t offset, uint8_t value) {
    if (offset >= kTc0 && offset < kTc0 + 2 * kChannels) {
        const size_t channel = (offset - kTc0) / 2u;
        uint16_t& c = compare_[channel];
        c = uint16_t((offset & 1) == 0 ? (value << 8) | (c & 0xFF) : (c & 0xFF00) | value);
        if ((regs_[kTscr1] & kTffca) != 0 && compares(channel)) {
            regs_[kTflg1] &= uint8_t(~(1u << channel));
        }
        update(m->now());
        return;
    }
    switch (offset) {
        case kTcnt:
        case kTcnt + 1: break;  // (writable in special modes only)
        case kTflg1:
        case kTflg2:
            if (running()) {
                regs_[offset] = uint8_t(regs_[offset] & ~value);
            }
            break;
        case kTscr1: regs_[kTscr1] = uint8_t((value & 0xF8) | (regs_[kTscr1] & kPrnt)); break;  // (PRNT is written once)
        case kTscr2: regs_[kTscr2] = value & 0x8F; break;
        case kCforc: break;  // (forces the pins, which nothing here looks at)
        case kTtov:
        case kTctl1:
        case kTctl2:
        case kPactl:
            if (value != 0) {
                model_gap::warn(stored, offset, "tim: ${:02x} written to register ${:04x}: the output pins and the pulse accumulator are not modelled",
                                value, 0x40 + offset);
            }
            regs_[offset] = value;
            break;
        default:
            if (offset < regs_.size()) {
                regs_[offset] = value;
            }
            break;
    }
    update(m->now());
}

void Tim::save(std::vector<uint8_t>& out) const {
    common::put_value(out, regs_);
    common::put_value(out, compare_);
    common::put_value(out, count_);
    common::put_value(out, base_);
    common::put_value(out, event_);
    common::put_value(out, inputs_);
}

void Tim::load(const uint8_t*& in) {
    common::get_value(in, regs_);
    common::get_value(in, compare_);
    common::get_value(in, count_);
    common::get_value(in, base_);
    common::get_value(in, event_);
    common::get_value(in, inputs_);
}

}  // namespace sim::mc9s12p
