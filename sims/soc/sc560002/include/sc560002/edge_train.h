// The edges that a tone wheel's sensor puts on a capture input. They come from outside the chip: no reset changes them.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "common/common.h"

namespace sim::sc560002 {

class EdgeTrain {
   public:
    // The time between two edges, in ticks. 0: the wheel stands.
    uint64_t period() const {
        return period_;
    }
    uint64_t next_edge() const {
        return next_edge_;
    }
    uint64_t edges() const {
        return edges_;
    }

    // The wheel turns with this period from `at` on. It keeps its place between two teeth, also while it stands: what
    // was left of the pitch takes the new period. An interval over several changes is thus the pitch over the wheel's
    // speed along it. An edge that has been taken after `at` already stays, and the new period counts from it. False:
    // it turned so before.
    bool set_period(uint64_t period, uint64_t at);
    // The next edge has come.
    void take_edge();

    // The teeth of a real wheel: interval k of a revolution is pattern[k] / kEven of the period. Empty: all are even.
    static constexpr uint32_t kEven = 65536;
    void set_pattern(std::vector<uint32_t> pattern) {
        pattern_ = std::move(pattern);
    }

    void save(std::vector<uint8_t>& out) const;  // (without the pattern)
    void load(const uint8_t*& in);

   private:
    uint64_t interval() const;  // to the next edge, at period_

    uint64_t period_ = 0;
    uint64_t next_edge_ = kNever;
    uint64_t edges_ = 0;
    double turned_ = 0;  // since the last edge, of a pitch, at the last change
    std::vector<uint32_t> pattern_;
};

}  // namespace sim::sc560002
