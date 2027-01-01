#include "sc560002/mios_counter.h"

#include <algorithm>

#include "common/common.h"
#include "common/snapshot_io.h"

namespace sim::sc560002 {

uint32_t ModulusCounter::count_after(uint64_t steps) const {
    return uint32_t(steps < to_overflow() ? base_ + steps : latch_ + (steps - to_overflow()) % period());
}

uint64_t ModulusCounter::next_overflow(uint64_t t) const {
    if (!running_) {
        return kNever;
    }
    const uint64_t step = steps(t);
    const uint64_t first = to_overflow();
    const uint64_t next = step < first ? first : first + ((step - first) / period() + 1) * period();
    return since_ + next * ticks_per_count();
}

uint64_t ModulusCounter::next_time_of(uint64_t t, uint32_t value) const {
    if (!running_) {
        return kNever;
    }
    const uint64_t step = steps(t);
    const uint64_t first = to_overflow();
    if (step < first && value > base_ + step) {
        return since_ + (value - uint64_t{base_}) * ticks_per_count();
    }
    if (value < latch_) {
        return kNever;
    }
    uint64_t next = first + (value - latch_);
    if (next <= step) {
        next += ((step - next) / period() + 1) * period();
    }
    return since_ + next * ticks_per_count();
}

void ModulusCounter::write_count(uint64_t now, uint32_t count) {
    latch_ = count;
    base_ = count;
    since_ = now;
}

void ModulusCounter::write_latch(uint64_t now, uint32_t latch) {
    const uint64_t step = steps(now);
    base_ = count_after(step);
    since_ += step * ticks_per_count();
    latch_ = latch;
}

void ModulusCounter::restart_count(uint64_t now) {
    base_ = at(now);
    since_ = now;
}

void ModulusCounter::run(uint64_t now, bool on) {
    if (on != running_) {
        restart_count(now);
        running_ = on;
    }
}

void ModulusCounter::set_period(uint32_t clocks_per_count, uint64_t ticks_per_clock) {
    clocks_per_count_ = clocks_per_count;
    ticks_per_clock_ = ticks_per_clock;
}

void ModulusCounter::change_period(uint64_t now, uint32_t clocks_per_count, uint64_t ticks_per_clock) {
    if (running_) {
        const uint64_t step = steps(now);
        const uint64_t clocks_into_count = (now - since_ - step * ticks_per_count()) / ticks_per_clock_;
        base_ = count_after(step);
        since_ = now - std::min(now, std::min<uint64_t>(clocks_into_count, clocks_per_count - 1) * ticks_per_clock);
    }
    set_period(clocks_per_count, ticks_per_clock);
}

void ModulusCounter::save(std::vector<uint8_t>& out) const {
    common::put_value(out, latch_);
    common::put_value(out, base_);
    common::put_value(out, since_);
    common::put_value(out, clocks_per_count_);
    common::put_value(out, ticks_per_clock_);
    common::put_value(out, running_);
}

void ModulusCounter::load(const uint8_t*& in) {
    common::get_value(in, latch_);
    common::get_value(in, base_);
    common::get_value(in, since_);
    common::get_value(in, clocks_per_count_);
    common::get_value(in, ticks_per_clock_);
    common::get_value(in, running_);
}

}  // namespace sim::sc560002
