// The outside world at a board's connectors, the same for every board: the CAN ports with the log of what passed on
// them, what a serial port sent, and the lines of a console; and the agent methods for CAN.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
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
        // As an adapter on the bus: one controller, with a queue. A burst of one id must not lose its earlier frames.
        CanSenderQueue sender_queue() const override {
            return CanSenderQueue::InOrder;
        }
        CanTransmitter transmitter_of(const CanFrame&) const override {
            return {.kind = CanTransmitter::Kind::Node};
        }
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

// The lines a device prints on its serial ports, each also in the simulator's log.
class Console {
   public:
    // `device` goes before a line in the log.
    explicit Console(std::string device) : device_(std::move(device)) {
    }
    // A byte of the port named `port`, or of the only one if that is empty. What cannot be printed is left out.
    void put(const std::string& port, uint8_t byte);
    std::vector<std::string> last(size_t lines) const;

   private:
    static constexpr size_t kLines = 200;
    static constexpr size_t kLineLimit = 4096;  // for a port that sends no text, and so no end of line
    std::string device_;
    std::map<std::string, std::string> open_;  // by port: the line so far
    std::deque<std::string> lines_;
};

}  // namespace sim::common
