// A counter of the MIOS: it counts up once in a whole number of system clocks, and at the overflow goes on from its
// modulus latch. Nothing happens in it from tick to tick: its count is worked out for the time that is asked for.
#pragma once

#include <cstdint>
#include <vector>

namespace sim::sc560002 {

class ModulusCounter {
   public:
    explicit ModulusCounter(uint32_t top) : top_(top) {
    }

    // The highest count.
    uint32_t top() const {
        return top_;
    }
    uint32_t latch() const {
        return latch_;
    }
    bool running() const {
        return running_;
    }
    uint32_t clocks_per_count() const {
        return clocks_per_count_;
    }

    // The count at `t`, not before the last change of the counter.
    uint32_t at(uint64_t t) const {
        return count_after(steps(t));
    }
    // The first overflow after `t`, and the first time after it that the count becomes `value`. kNever: none as it is
    // now.
    uint64_t next_overflow(uint64_t t) const;
    uint64_t next_time_of(uint64_t t, uint32_t value) const;

    // A write of the count goes to the latch as well.
    void write_count(uint64_t now, uint32_t count);
    // Loaded at the next overflow.
    void write_latch(uint64_t now, uint32_t latch);
    // Starts a new count, of the length that set_period() gives it next.
    void restart_count(uint64_t now);
    void run(uint64_t now, bool on);

    void set_period(uint32_t clocks_per_count, uint64_t ticks_per_clock);
    // The same for a counter that goes on: as many system clocks into its count as it was, or at the end of the new
    // one.
    void change_period(uint64_t now, uint32_t clocks_per_count, uint64_t ticks_per_clock);

    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);

   private:
    uint64_t ticks_per_count() const {
        return clocks_per_count_ * ticks_per_clock_;
    }
    uint64_t steps(uint64_t t) const {
        return running_ && t > since_ ? (t - since_) / ticks_per_count() : 0;
    }
    // Steps to the first overflow, and between two later ones.
    uint64_t to_overflow() const {
        return uint64_t{top_} + 1 - base_;
    }
    uint64_t period() const {
        return uint64_t{top_} + 1 - latch_;
    }
    uint32_t count_after(uint64_t steps) const;

    uint32_t top_;
    uint32_t latch_ = 0;
    uint32_t base_ = 0;  // the count at since_; of a counter that stands, its count
    uint64_t since_ = 0;
    uint32_t clocks_per_count_ = 1;
    uint64_t ticks_per_clock_ = 1;
    bool running_ = false;
};

}  // namespace sim::sc560002
