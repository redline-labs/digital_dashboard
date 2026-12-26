// The outside world at a board's connectors, the same for every board: the CAN ports with the log of what passed on
// them, and what a serial port sent; and the agent methods for both.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "common/can_bus.h"
#include "host/control.h"

namespace sim::common {

// The other end of each of a board's CAN buses.
class CanPorts {
   public:
    using Sink = std::function<void(const CanFrame& frame, uint64_t sim_us)>;

    // `hz`: of the machine whose ticks the buses are on.
    explicit CanPorts(uint64_t hz) : hz_(hz) {
    }
    // The next port, on `bus`, which must outlive this.
    void add(std::string name, CanBus& bus);

    const std::vector<std::string>& names() const {
        return names_;
    }
    // A port there is not takes no frame and has no sink.
    void send(size_t port, const CanFrame& frame, uint64_t now);
    void set_sink(size_t port, Sink sink);

    // can.send and can.recv. `now` gives the machine's time.
    void add_methods(ControlMethods& methods, std::function<uint64_t()> now);

   private:
    struct Node final : CanNode {
        Node(CanPorts& ports, size_t number, CanBus& on) : owner(ports), index(number), bus(on) {
        }
        bool receive(const CanFrame& frame, const CanNode& from, uint64_t now) override;
        CanPorts& owner;
        size_t index;
        CanBus& bus;
        Sink sink;
    };
    struct Logged {
        uint64_t t;
        size_t port;
        CanFrame frame;
        bool from_device;
    };
    static constexpr size_t kLogLimit = 200'000;

    void log(size_t port, const CanFrame& frame, uint64_t now, bool from_device);
    size_t port_named(const std::string& name) const;
    json received(const json& params) const;

    uint64_t hz_;
    std::vector<std::string> names_;
    std::vector<std::unique_ptr<Node>> nodes_;  // the buses hold their addresses
    std::deque<Logged> log_;
    uint64_t logged_total_ = 0;
};

// The last bytes of a stream, and where in it they are.
class ByteLog {
   public:
    explicit ByteLog(size_t limit = size_t{1} << 20) : limit_(limit) {
    }
    void push(uint8_t byte);
    uint64_t total() const {
        return total_;
    }
    // From byte `position` of the stream, or the oldest there still is after it.
    std::vector<uint8_t> since(uint64_t position) const;

   private:
    size_t limit_;
    std::deque<uint8_t> bytes_;
    uint64_t total_ = 0;
};

}  // namespace sim::common
