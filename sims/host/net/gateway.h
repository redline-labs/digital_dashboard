// The far end of a simulated device's Ethernet: a small router on a private subnet that the device's own network
// stack talks to, the way a unit on a bench talks to the LAN it is plugged into. It is frames in, frames out, and
// no sockets -- what reaches the host is the Forwarder's (forwarder.h).
//
//   ARP     answers for the gateway's address, asks for the device's when it needs it, learns it from what it sends
//   DHCP    offers and acknowledges the one address on the subnet the device can have
//   ICMP    answers an echo request to the gateway
//   TCP     opens connections TO the device (a port forward's far side), and carries bytes both ways with
//           retransmission on simulated time. The device cannot open connections out: there is nothing behind the
//           gateway, so its SYNs are reset.
//
// Everything else is dropped: other UDP, IPv6, fragments, frames whose lengths or checksums are wrong. TCP keeps
// only in-order data (an out-of-order segment is acknowledged with what it still waits for, and the device resends),
// which is the simple half of TCP that a LAN with no loss needs.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace sim::host::net {

using Mac = std::array<uint8_t, 6>;
using Ip = uint32_t;  // host order: 10.0.2.2 is 0x0A000202

constexpr Ip ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    return Ip{a} << 24 | Ip{b} << 16 | Ip{c} << 8 | Ip{d};
}

struct GatewayConfig {
    Mac mac{0x02, 0x00, 0x00, 0x00, 0x00, 0x02};  // locally administered
    Ip gateway = ip(10, 0, 2, 2);
    Ip device = ip(10, 0, 2, 15);  // what DHCP hands out
    Ip netmask = ip(255, 255, 255, 0);
    uint32_t lease_seconds = 86400;
    double retransmit_seconds = 0.5;
    unsigned max_retransmits = 8;
};

// The internet checksum (RFC 1071) of `bytes`, continuing from `sum` (for a pseudo-header).
uint16_t checksum(std::span<const uint8_t> bytes, uint32_t sum = 0);

class Gateway {
   public:
    explicit Gateway(GatewayConfig config = {});

    // Frames toward the device, without FCS.
    std::function<void(std::span<const uint8_t>)> to_device;

    // A frame the device sent, at simulated time `now` (seconds).
    void from_device(std::span<const uint8_t> frame, double now);
    // Retransmits what is due. Call as time passes.
    void tick(double now);

    // A TCP connection to the device's `port`. The callbacks are made from from_device() and tick().
    struct Handlers {
        std::function<void()> connected;
        std::function<void(std::span<const uint8_t>)> data;
        std::function<void()> closed;  // the device closed or reset it, or it timed out; the id is gone after
    };
    using ConnectionId = uint32_t;
    ConnectionId connect(uint16_t port, Handlers handlers, double now);
    // Bytes to the device; queued until it has room. False if the connection is gone.
    bool send(ConnectionId id, std::span<const uint8_t> bytes, double now);
    // Our side is done sending: a FIN once the queue has drained.
    void close(ConnectionId id, double now);
    // Abandon it with a reset (no callback).
    void abort(ConnectionId id);
    size_t connections() const {
        return tcp_.size();
    }
    // Those whose handshake with the device has completed.
    size_t established() const;

    std::optional<Mac> device_mac() const {
        return device_mac_;
    }
    bool leased() const {
        return leased_;
    }
    const GatewayConfig& config() const {
        return cfg_;
    }

    // What was refused, for tests and a log.
    struct Counts {
        uint64_t malformed = 0;  // too short, inconsistent lengths, bad checksum
        uint64_t ignored = 0;    // well formed, but nothing here for it
        uint64_t offers = 0, acks = 0, naks = 0, echoes = 0, resets = 0;
    };
    const Counts& counts() const {
        return counts_;
    }

   private:
    enum class State : uint8_t { SynSent, Established, FinSent, Closed };
    struct Tcp {
        uint16_t local_port = 0, remote_port = 0;
        State state = State::SynSent;
        uint32_t snd_una = 0, snd_nxt = 0, rcv_nxt = 0;
        uint32_t window = 0;  // the device's
        uint16_t mss = 536;
        std::deque<uint8_t> unacked_and_queued;  // from snd_una on
        bool fin_wanted = false, fin_sent = false, peer_fin = false;
        double last_send = 0;
        unsigned retries = 0;
        Handlers handlers;
    };

    void arp(std::span<const uint8_t> payload);
    void ipv4(std::span<const uint8_t> frame, double now);
    void udp(Ip src, std::span<const uint8_t> segment);
    void dhcp(std::span<const uint8_t> message);
    void icmp(Ip src, std::span<const uint8_t> message);
    void tcp(Ip src, std::span<const uint8_t> segment, double now);
    void transmit(ConnectionId id, Tcp& c, double now);
    void send_segment(const Tcp& c, uint32_t seq, uint8_t flags, std::span<const uint8_t> data, bool syn_mss = false);
    void send_ip(Ip dst, uint8_t protocol, std::span<const uint8_t> payload, const Mac& dst_mac);
    void send_reset(Ip dst, uint16_t src_port, uint16_t dst_port, uint32_t seq, uint32_t ack, bool with_ack);
    void finish(ConnectionId id);

    GatewayConfig cfg_;
    std::optional<Mac> device_mac_;
    bool leased_ = false;
    uint16_t ip_id_ = 1;
    uint16_t next_port_ = 40000;
    uint32_t next_isn_ = 0x1000;
    ConnectionId next_id_ = 1;
    std::map<ConnectionId, Tcp> tcp_;
    Counts counts_;
};

}  // namespace sim::host::net
