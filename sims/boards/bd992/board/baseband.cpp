#include "bd992/board/baseband.h"

#include <algorithm>

#include "common/model_gap.h"
#include "common/registers.h"
#include "common/snapshot_io.h"

namespace sim::bd992 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

sim::model_gap::Once<1> late_ack;

}  // namespace

BasebandEpochPage::BasebandEpochPage(std::string name) : MmioDevice(std::move(name), common::Timing::Timed) {
    reset();
}

uint64_t BasebandEpochPage::epoch_at(uint64_t n) const {
    if (!host) {
        return kNever;
    }
    // exact on average: a millisecond is not a whole number of core cycles
    return n * host->hz() / kEpochHz;
}

uint32_t BasebandEpochPage::clock() const {
    if (!host) {
        return 0;
    }
    const uint64_t now = host->now();
    const uint64_t ms = now * kEpochHz / host->hz();
    // the epoch_at() rounding can put `now` a cycle before the millisecond it computed
    const uint64_t start = std::min(epoch_at(ms), now);
    const uint64_t ticks = std::min<uint64_t>((now - start) * kClockHz / host->hz(), 2 * kHalfCount - 1);
    const bool second_half = ticks >= kHalfCount;
    const uint32_t count = kHalfCount - 1 - static_cast<uint32_t>(second_half ? ticks - kHalfCount : ticks);
    const uint32_t half = (count == 0) != second_half ? 1u : 0u;  // the bit turns over as the count reaches 0
    return static_cast<uint32_t>(ms & 0xFFFFu) << 16 | count << 1 | half;
}

uint32_t BasebandEpochPage::word(uint32_t at) const {
    if (at == kClock) {
        return clock();
    }
    if (at == kEpoch) {
        // status in the low half, over the bits the firmware stored; the overrun half reads 0
        return (regs_[at / 4] & 0xFFFFu & ~uint32_t{kEpochBit | kOtherBit}) | pending_;
    }
    return regs_[at / 4];
}

uint32_t BasebandEpochPage::read(uint32_t offset, unsigned size) {
    return peek(offset, size);
}

uint32_t BasebandEpochPage::peek(uint32_t offset, unsigned size) {
    return Word::slice(word(offset & 0xFFCu), offset, size);
}

void BasebandEpochPage::write(uint32_t offset, unsigned size, uint32_t value) {
    const uint32_t at = offset & 0xFFCu;
    if (at == kClock) {
        return;
    }
    if (at != kEpoch) {
        regs_[at / 4] = Word::merge(regs_[at / 4], offset, size, value);
        return;
    }
    const uint32_t mask = Word::merge(0, offset, size, 0xFFFFFFFFu);
    const uint32_t v = Word::merge(0, offset, size, value);
    // the low half is storage apart from the status bits; the high half acknowledges
    regs_[at / 4] = (regs_[at / 4] & ~(mask & 0xFFFFu)) | (v & mask & 0xFFFFu);
    if (mask & 0xFFFF0000u) {
        pending_ = static_cast<uint16_t>(pending_ & ~((v >> 16) & (kEpochBit | kOtherBit)));
    }
    update();
}

uint64_t BasebandEpochPage::next_event() const {
    return epoch_at(epochs_ + 1);
}

void BasebandEpochPage::sync(uint64_t now) {
    while (epoch_at(epochs_ + 1) <= now) {
        ++epochs_;
        if (pending_ & kEpochBit) {
            ++late_;
            sim::model_gap::warn(late_ack, "{}: an epoch came before the last was acknowledged (not reported as an "
                                           "overrun)", name());
        }
        pending_ = static_cast<uint16_t>(pending_ | kEpochBit | kOtherBit);
    }
    update();
}

void BasebandEpochPage::update() {
    const bool level = (pending_ & (kEpochBit | kOtherBit)) != 0;
    if (level != level_) {
        level_ = level;
        irq.set(level, host ? host->now() : 0);
    }
}

void BasebandEpochPage::reset() {
    regs_.fill(0);
    pending_ = 0;
    epochs_ = host ? host->now() * kEpochHz / host->hz() : 0;
    late_ = 0;
    if (level_) {
        level_ = false;
        irq.set(false, host ? host->now() : 0);
    }
}

void BasebandEpochPage::save(std::vector<uint8_t>& out) const {
    for (uint32_t r : regs_) {
        common::put_value(out, r);
    }
    common::put_value(out, pending_);
    common::put_value(out, epochs_);
    common::put_value(out, late_);
    common::put_value(out, level_);
}

void BasebandEpochPage::load(const uint8_t*& in) {
    for (uint32_t& r : regs_) {
        common::get_value(in, r);
    }
    common::get_value(in, pending_);
    common::get_value(in, epochs_);
    common::get_value(in, late_);
    common::get_value(in, level_);
}

}  // namespace sim::bd992
