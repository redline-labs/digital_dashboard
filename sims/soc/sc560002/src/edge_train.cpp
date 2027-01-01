#include "sc560002/edge_train.h"

#include <algorithm>
#include <cmath>

#include "common/snapshot_io.h"

namespace sim::sc560002 {

uint64_t EdgeTrain::interval() const {
    if (pattern_.empty()) {
        return period_;
    }
    return std::max<uint64_t>(1, period_ * pattern_[size_t(edges_ % pattern_.size())] / kEven);
}

bool EdgeTrain::set_period(uint64_t period, uint64_t at) {
    if (period == period_) {
        return false;
    }
    uint64_t from = at;
    if (next_edge_ != kNever) {
        // (where an edge would have been at this period: before the start of time, perhaps)
        const int64_t last_edge = int64_t(next_edge_) - int64_t(interval());
        from = uint64_t(std::max(int64_t(at), last_edge));
        turned_ = double(int64_t(from) - last_edge) / double(interval());  // less than 1
    }
    period_ = period;
    next_edge_ = kNever;
    if (period != 0) {
        const double rest = (1.0 - turned_) * double(interval());
        next_edge_ = from + uint64_t(std::ceil(rest));
    }
    return true;
}

void EdgeTrain::take_edge() {
    edges_++;
    next_edge_ += interval();
}

void EdgeTrain::save(std::vector<uint8_t>& out) const {
    common::put_value(out, period_);
    common::put_value(out, next_edge_);
    common::put_value(out, edges_);
    common::put_value(out, turned_);
}

void EdgeTrain::load(const uint8_t*& in) {
    common::get_value(in, period_);
    common::get_value(in, next_edge_);
    common::get_value(in, edges_);
    common::get_value(in, turned_);
}

}  // namespace sim::sc560002
