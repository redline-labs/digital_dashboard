// The cable between a simulated MAC and a Gateway, as a device in the machine's schedule: a frame the MAC sends
// reaches the gateway at once, and what the gateway sends back arrives a wire's latency later, in a sync of its own
// -- never inside the MAC's transmit, which is still walking its descriptors. While connections are open it ticks
// the gateway, so TCP retransmits on simulated time. TCP connections are not part of a snapshot.
#pragma once

#include <deque>
#include <functional>
#include <span>
#include <vector>

#include "common/mmio.h"
#include "common/timed.h"
#include "net/gateway.h"

namespace sim::host::net {

class Link final : public common::Timed {
   public:
    // `host` gives the time; `to_mac` stores a frame in the MAC (false: it dropped it).
    Link(Gateway& gateway, common::BusHost& host, std::function<bool(std::span<const uint8_t>)> to_mac);

    // A frame the MAC put on the wire.
    void from_mac(std::span<const uint8_t> frame);
    double seconds() const;

    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void reset() override;

    uint64_t delivered() const {
        return delivered_;
    }
    uint64_t refused() const {
        return refused_;
    }

   private:
    struct Pending {
        uint64_t at;
        std::vector<uint8_t> frame;
    };
    Gateway& gw_;
    common::BusHost& host_;
    std::function<bool(std::span<const uint8_t>)> to_mac_;
    std::deque<Pending> pending_;
    uint64_t latency_, tick_period_, next_tick_ = 0;
    uint64_t delivered_ = 0, refused_ = 0;
};

}  // namespace sim::host::net
