// A simulated PDM32 as libs/pdm_protocol's other end, in the same process and on the unit's own time.
#pragma once

#include <algorithm>
#include <chrono>
#include <deque>
#include <optional>

#include "common/can_bus.h"
#include "pdm32/top/instance.h"
#include "pdm_protocol/link.h"

namespace sim::pdm32::test {

// The bus between a simulated unit and a host. The unit's time passes while the host sends or waits, and only then.
class SimLink final : public pdm_protocol::Link, public common::CanNode {
   public:
    explicit SimLink(Instance& unit) : unit_(unit) {
        unit.board.can.attach(*this);
    }

    void send(const helpers::CanFrame& frame) override {
        // A full frame at 1 Mbit/s. Without it a block of data would arrive faster than the unit's five buffers empty.
        pass(std::chrono::microseconds(130));
        ++frames;
        if (frames != lose) {
            unit_.board.can.send(*this, frame, unit_.m().now());
        }
    }
    std::optional<helpers::CanFrame> receive(pdm_protocol::Duration wait) override {
        const pdm_protocol::Duration end = now() + wait;
        while (received_.empty() && now() < end) {
            pass(std::min<pdm_protocol::Duration>(std::chrono::microseconds(100), end - now()));
        }
        if (received_.empty()) {
            return std::nullopt;
        }
        const helpers::CanFrame frame = received_.front();
        received_.pop_front();
        return frame;
    }
    pdm_protocol::Duration now() override {
        return time_;
    }
    bool receive(const common::CanFrame& frame, const common::CanNode&, uint64_t) override {
        ++frames;
        if (frames != lose) {
            received_.push_back(frame);
        }
        return true;  // acknowledged
    }

    // Lets the unit run by itself.
    void pass(pdm_protocol::Duration period) {
        time_ += period;
        unit_.run_until_seconds(start_ + std::chrono::duration<double>(time_).count());
    }

    size_t frames = 0;
    size_t lose = 0;  // the frame with this number, from either side

   private:
    Instance& unit_;
    double start_ = unit_.seconds();
    pdm_protocol::Duration time_{0};
    std::deque<helpers::CanFrame> received_;
};

}  // namespace sim::pdm32::test
