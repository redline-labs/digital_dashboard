// Host TCP ports forwarded to a simulated device's ports through its Gateway: what lets a browser, or a node that
// would connect to the real device, connect to the simulated one instead. Each rule listens on the host (loopback by
// default); each connection accepted there becomes a Gateway connection to the device's port, and bytes go both
// ways. Non-blocking: poll() does everything, on the simulation's thread, as simulated time passes.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "net/gateway.h"

namespace sim::host::net {

struct Forward {
    uint16_t host_port = 0;  // 0: any free port (bound_ports() says which)
    uint16_t device_port = 0;
};

// "8080:80,5017:5017" -> rules. nullopt for anything else (an empty string is no rules).
std::optional<std::vector<Forward>> parse_forwards(const std::string& text);

class Forwarder {
   public:
    // Throws std::runtime_error naming the port that cannot be listened on.
    Forwarder(Gateway& gateway, std::vector<Forward> rules, const std::string& bind_address = "127.0.0.1");
    ~Forwarder();
    Forwarder(const Forwarder&) = delete;
    Forwarder& operator=(const Forwarder&) = delete;

    // Accepts, moves bytes both ways, and ticks the gateway.
    void poll(double now);

    std::vector<uint16_t> bound_ports() const;
    size_t open_connections() const {
        return conns_.size();
    }

   private:
    struct Listener {
        int fd = -1;
        Forward rule;
        uint16_t bound = 0;
    };
    struct Conn {
        int fd = -1;
        Gateway::ConnectionId id = 0;
        std::vector<uint8_t> to_host;
        bool device_closed = false;  // nothing more will come from the device
        bool host_eof = false;
        bool gone = false;           // the gateway forgot it (reset or timed out)
    };

    void drop(int fd);

    Gateway& gw_;
    std::vector<Listener> listeners_;
    std::map<int, Conn> conns_;  // by host socket
};

}  // namespace sim::host::net
