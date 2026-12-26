// CAN in and out of a running simulator as candump text: a node that formats every frame on a bus ("(seconds) canN
// ID#DATA"), and the frames of a candump log sent onto the buses at their times.
#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "common/can_bus.h"
#include "common/timed.h"

namespace sim::common {

// "(0.123456) can0 123#11223344"
std::string format_candump(const CanFrame& frame, int bus, uint64_t now, uint64_t hz);

// Every frame on a bus, to `on_frame`.
class CanListener final : public CanNode {
   public:
    CanListener(int bus, std::function<void(const CanFrame&, int bus, uint64_t now)> on_frame)
        : bus_(bus), on_frame_(std::move(on_frame)) {
    }
    uint64_t frames = 0;
    bool receive(const CanFrame& frame, const CanNode&, uint64_t now) override {
        frames++;
        on_frame_(frame, bus_, now);
        return true;
    }

   private:
    int bus_;
    std::function<void(const CanFrame&, int, uint64_t)> on_frame_;
};

// Frames sent at their times (an input: synced before the devices that receive them).
class CanInjector final : public Timed, public CanNode {
   public:
    struct Entry {
        uint64_t at;
        size_t bus;
        CanFrame frame;
    };
    // `buses` by the log's numbers; a frame for one past the last goes to the last.
    CanInjector(std::vector<CanBus*> buses, std::vector<Entry> entries)
        : Timed("candump_in", Timing::Input), buses_(std::move(buses)), entries_(std::move(entries)) {
    }
    uint64_t next_event() const override {
        return next_ < entries_.size() ? entries_[next_].at : kNever;
    }
    void sync(uint64_t now) override {
        while (next_ < entries_.size() && entries_[next_].at <= now) {
            const Entry& e = entries_[next_++];
            buses_[std::min(e.bus, buses_.size() - 1)]->send(*this, e.frame, e.at);
        }
    }
    bool receive(const CanFrame&, const CanNode&, uint64_t) override {
        return false;
    }
    // As an adapter that replays the log: none of its frames is lost to a later one.
    CanSenderQueue sender_queue() const override {
        return CanSenderQueue::InOrder;
    }
    CanTransmitter transmitter_of(const CanFrame&) const override {
        return {.kind = CanTransmitter::Kind::Node};
    }

   private:
    std::vector<CanBus*> buses_;
    std::vector<Entry> entries_;
    size_t next_ = 0;
};

// A candump log's frames ("(t) canN ID#DATA", or ID#R for a remote frame), the first at `start_s`, the rest at
// their offsets from it. A line that is not one is skipped. Throws std::runtime_error when the file cannot be read.
std::vector<CanInjector::Entry> read_candump(const std::string& path, uint64_t hz, double start_s = 0.3);
std::vector<CanInjector::Entry> parse_candump(const std::string& text, uint64_t hz, double start_s = 0.3);

}  // namespace sim::common
