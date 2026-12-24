// The MultiCAN module: 32 message objects in lists, two nodes, the command panel, the message pending registers and the
// interrupt lines.
//
// The wire is modelled here, on the controller's side of each CanBus: frames from the outside queue up and go over it one at
// a time, at the programmed bit rate and after arbitration against this node's own, so frames a host hands over
// together arrive as far apart as a real bus would have them.
//
// Not modelled: stuff bits and errors of any kind -- every frame is acknowledged, the error counters stay 0 and LEC never
// tells of one -- FIFO and gateway objects, analyzer and loop-back mode, the frame counter.
#pragma once

#include <array>
#include <deque>

#include "c166/machine.h"
#include "common/can_bus.h"

namespace sim::xc2300d {

inline constexpr size_t kCanNodes = 2;
inline constexpr size_t kMessageObjects = 32;

class MultiCan final : public c166::Device {
   public:
    MultiCan();

    void attach_bus(size_t node, common::CanBus& bus);

    // Bits a second; 0 while the node is off the bus.
    uint32_t bit_rate(size_t node) const;
    uint64_t frames_sent(size_t node) const {
        return nodes_.at(node).sent;
    }
    uint64_t frames_received(size_t node) const {
        return nodes_.at(node).received;
    }
    // Frames from the bus no object took, or that came while the node was off it.
    uint64_t frames_missed(size_t node) const {
        return nodes_.at(node).missed;
    }

    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void attach(c166::Machine& machine) override;
    void reset() override;
    void write(uint32_t address, uint16_t value, uint16_t mask) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    enum class Wire : uint8_t { Idle, Sending, Receiving };
    struct Node final : public common::CanNode {
        MultiCan* owner = nullptr;
        size_t index = 0;
        common::CanBus* bus = nullptr;
        Wire wire = Wire::Idle;
        size_t sender = 0;  // the object whose frame it is, Sending
        common::CanFrame on_wire;
        uint64_t event = kNever;  // the end of the frame on the wire, or when the bus is free for the next
        uint64_t free_at = 0;
        std::deque<common::CanFrame> incoming;
        uint64_t sent = 0;
        uint64_t received = 0;
        uint64_t missed = 0;

        bool receive(const common::CanFrame& frame, const common::CanNode& from, uint64_t now) override {
            return owner->take(*this, frame, from, now);
        }
    };
    static constexpr uint8_t kNoObject = 0xFF;

    bool take(Node& node, const common::CanFrame& frame, const common::CanNode& from, uint64_t now);
    bool online(const Node& node) const;
    uint64_t bit_cycles(const Node& node) const;
    void arbitrate(Node& node, uint64_t now);
    void finish(Node& node, uint64_t now);
    void deliver(Node& node, const common::CanFrame& frame);
    bool accepts(size_t object, const common::CanFrame& frame) const;
    size_t next_to_send(const Node& node) const;  // kMessageObjects: none
    common::CanFrame frame_of(size_t object) const;
    void message_event(size_t object, bool sent);

    uint16_t object_reg(size_t object, uint32_t offset) const;
    void set_object_reg(size_t object, uint32_t offset, uint16_t value);
    void interrupt(unsigned line);
    void show_index(size_t k);

    void panel(uint16_t command);
    void move(size_t object, size_t list);
    void publish_lists();

    std::array<Node, kCanNodes> nodes_{};
    // The objects of each list, in order. List 0 has the unallocated ones; node x's is x + 1.
    std::array<std::array<uint8_t, kMessageObjects>, 8> lists_{};
    std::array<uint8_t, 8> list_size_{};
};

}  // namespace sim::xc2300d
