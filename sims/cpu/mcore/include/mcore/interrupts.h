// The interrupt controller as the core sees it. The core does not know which one it has: that is the chip's, and the
// devices' interrupt lines end on it.
#pragma once

#include <cstdint>

#include "common/irq_line.h"

namespace sim::mcore {

class InterruptController : public common::IrqSink {
   public:
    struct Request {
        uint32_t vector = 0;  // 0: there is none
        bool fast = false;

        explicit operator bool() const { return vector != 0; }
    };
    virtual Request request() const = 0;

    // The fast interrupts of the levels 0 to this one are masked; -1: none are.
    virtual int masked_level() const {
        return -1;
    }

    // The line of the cache (address >> 4) whose fetch a store to the controller waits behind
    // (Machine::line_fetched_before_a_store), or kNoLine.
    static constexpr uint32_t kNoLine = ~0u;
    virtual uint32_t store_behind_line() const {
        return kNoLine;
    }
    // That fetch is over and took `ticks`, or 0 if there was none after all: the stores behind it go now.
    virtual void line_fetched(uint64_t ticks) {
        (void)ticks;
    }

   protected:
    ~InterruptController() = default;
};

}  // namespace sim::mcore
