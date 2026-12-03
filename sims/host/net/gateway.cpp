#include "net/gateway.h"

#include <algorithm>
#include <utility>

namespace sim::host::net {

namespace {

constexpr uint16_t kEtherArp = 0x0806, kEtherIpv4 = 0x0800;
constexpr uint8_t kIcmp = 1, kTcp = 6, kUdp = 17;
constexpr uint8_t kFin = 0x01, kSyn = 0x02, kRst = 0x04, kPsh = 0x08, kAck = 0x10;
constexpr uint16_t kDhcpServer = 67, kDhcpClient = 68;
constexpr uint32_t kDhcpMagic = 0x63825363;
constexpr uint8_t kDiscover = 1, kOffer = 2, kRequest = 3, kDecline = 4, kAckMsg = 5, kNak = 6, kRelease = 7;
constexpr uint16_t kOurWindow = 65535, kOurMss = 1460;
constexpr Mac kBroadcastMac{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

uint16_t be16(std::span<const uint8_t> b, size_t at) {
    return static_cast<uint16_t>(b[at] << 8 | b[at + 1]);
}
uint32_t be32(std::span<const uint8_t> b, size_t at) {
    return uint32_t{b[at]} << 24 | uint32_t{b[at + 1]} << 16 | uint32_t{b[at + 2]} << 8 | uint32_t{b[at + 3]};
}
void put16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}
void put32(std::vector<uint8_t>& out, uint32_t v) {
    put16(out, static_cast<uint16_t>(v >> 16));
    put16(out, static_cast<uint16_t>(v));
}
void set16(std::vector<uint8_t>& out, size_t at, uint16_t v) {
    out[at] = static_cast<uint8_t>(v >> 8);
    out[at + 1] = static_cast<uint8_t>(v);
}

// The sum of the IPv4 pseudo-header that TCP and UDP checksums cover.
uint32_t pseudo(Ip src, Ip dst, uint8_t protocol, size_t length) {
    return (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + protocol + static_cast<uint32_t>(length);
}

// seq a is after b, in modulo-2^32 sequence space
bool after(uint32_t a, uint32_t b) {
    return static_cast<int32_t>(a - b) > 0;
}

}  // namespace

uint16_t checksum(std::span<const uint8_t> bytes, uint32_t sum) {
    for (size_t k = 0; k + 1 < bytes.size(); k += 2) {
        sum += be16(bytes, k);
    }
    if (bytes.size() % 2 != 0) {
        sum += uint32_t{bytes.back()} << 8;
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    return static_cast<uint16_t>(~sum);
}

Gateway::Gateway(GatewayConfig config) : cfg_(config) {
}

void Gateway::from_device(std::span<const uint8_t> frame, double now) {
    if (frame.size() < 14) {
        ++counts_.malformed;
        return;
    }
    switch (be16(frame, 12)) {
        case kEtherArp:
            arp(frame.subspan(14));
            return;
        case kEtherIpv4:
            ipv4(frame, now);
            return;
        default:
            ++counts_.ignored;  // IPv6 and the rest: nothing here speaks them
            return;
    }
}

void Gateway::arp(std::span<const uint8_t> p) {
    if (p.size() < 28 || be16(p, 0) != 1 || be16(p, 2) != kEtherIpv4 || p[4] != 6 || p[5] != 4) {
        ++counts_.malformed;
        return;
    }
    const uint16_t op = be16(p, 6);
    Mac sender{};
    std::copy_n(p.begin() + 8, 6, sender.begin());
    const Ip sender_ip = be32(p, 14), target_ip = be32(p, 24);
    if (sender_ip == cfg_.device) {
        device_mac_ = sender;
    }
    if (op != 1 || target_ip != cfg_.gateway) {
        ++counts_.ignored;
        return;
    }
    std::vector<uint8_t> f(sender.begin(), sender.end());
    f.insert(f.end(), cfg_.mac.begin(), cfg_.mac.end());
    put16(f, kEtherArp);
    put16(f, 1);
    put16(f, kEtherIpv4);
    f.push_back(6);
    f.push_back(4);
    put16(f, 2);  // reply
    f.insert(f.end(), cfg_.mac.begin(), cfg_.mac.end());
    put32(f, cfg_.gateway);
    f.insert(f.end(), sender.begin(), sender.end());
    put32(f, sender_ip);
    f.resize(60, 0);
    if (to_device) to_device(f);
}

void Gateway::ipv4(std::span<const uint8_t> frame, double now) {
    const std::span<const uint8_t> ip = frame.subspan(14);
    if (ip.size() < 20 || (ip[0] >> 4) != 4) {
        ++counts_.malformed;
        return;
    }
    const size_t ihl = size_t{ip[0] & 0x0Fu} * 4;
    const size_t total = be16(ip, 2);
    if (ihl < 20 || total < ihl || total > ip.size() || checksum(ip.first(ihl)) != 0) {
        ++counts_.malformed;
        return;
    }
    const Ip src = be32(ip, 12), dst = be32(ip, 16);
    if (src == cfg_.device) {
        Mac m{};
        std::copy_n(frame.begin() + 6, 6, m.begin());
        device_mac_ = m;
    }
    if ((be16(ip, 6) & 0x3FFF) != 0) {
        ++counts_.ignored;  // a fragment: none of this needs datagrams that large
        return;
    }
    const std::span<const uint8_t> payload = ip.subspan(ihl, total - ihl);
    const Ip subnet_broadcast = (cfg_.gateway & cfg_.netmask) | ~cfg_.netmask;
    switch (ip[9]) {
        case kUdp:
            if (dst == cfg_.gateway || dst == 0xFFFFFFFF || dst == subnet_broadcast) {
                if (payload.size() < 8 || be16(payload, 4) < 8 || be16(payload, 4) > payload.size()) {
                    ++counts_.malformed;
                    return;
                }
                const std::span<const uint8_t> segment = payload.first(be16(payload, 4));
                if (be16(segment, 6) != 0 && checksum(segment, pseudo(src, dst, kUdp, segment.size())) != 0) {
                    ++counts_.malformed;
                    return;
                }
                udp(src, segment);
                return;
            }
            break;
        case kIcmp:
            if (dst == cfg_.gateway) {
                icmp(src, payload);
                return;
            }
            break;
        case kTcp:
            if (dst == cfg_.gateway) {
                if (payload.size() < 20 || checksum(payload, pseudo(src, dst, kTcp, payload.size())) != 0) {
                    ++counts_.malformed;
                    return;
                }
                tcp(src, payload, now);
                return;
            }
            break;
        default:
            break;
    }
    ++counts_.ignored;  // nothing is routed past the gateway
}

void Gateway::udp(Ip src, std::span<const uint8_t> segment) {
    (void)src;
    if (be16(segment, 2) == kDhcpServer) {
        dhcp(segment.subspan(8));
        return;
    }
    ++counts_.ignored;
}

void Gateway::dhcp(std::span<const uint8_t> m) {
    if (m.size() < 240 || m[0] != 1 || m[1] != 1 || m[2] != 6 || be32(m, 236) != kDhcpMagic) {
        ++counts_.malformed;
        return;
    }
    uint8_t type = 0;
    std::optional<Ip> requested, server;
    for (size_t at = 240;;) {
        if (at >= m.size()) {
            ++counts_.malformed;  // no end option
            return;
        }
        const uint8_t code = m[at];
        if (code == 255) {
            break;
        }
        if (code == 0) {
            ++at;
            continue;
        }
        if (at + 2 > m.size() || at + 2 + m[at + 1] > m.size()) {
            ++counts_.malformed;
            return;
        }
        const uint8_t len = m[at + 1];
        const std::span<const uint8_t> v = m.subspan(at + 2, len);
        if (code == 53 && len == 1) type = v[0];
        if (code == 50 && len == 4) requested = be32(v, 0);
        if (code == 54 && len == 4) server = be32(v, 0);
        at += 2 + size_t{len};
    }
    Mac chaddr{};
    std::copy_n(m.begin() + 28, 6, chaddr.begin());
    uint8_t reply = 0;
    switch (type) {
        case kDiscover:
            reply = kOffer;
            break;
        case kRequest: {
            if (server && *server != cfg_.gateway) {
                ++counts_.ignored;  // the device chose another server's offer
                return;
            }
            const Ip wanted = requested ? *requested : be32(m, 12);  // ciaddr when renewing
            reply = wanted == cfg_.device ? kAckMsg : kNak;
            break;
        }
        case kRelease:
            leased_ = false;
            ++counts_.ignored;
            return;
        case kDecline:
        default:
            ++counts_.ignored;
            return;
    }
    device_mac_ = chaddr;

    std::vector<uint8_t> d;
    d.push_back(2);  // BOOTREPLY
    d.push_back(1);
    d.push_back(6);
    d.push_back(0);
    d.insert(d.end(), m.begin() + 4, m.begin() + 8);  // xid
    put16(d, 0);
    d.insert(d.end(), m.begin() + 10, m.begin() + 12);  // flags
    put32(d, 0);                                         // ciaddr
    put32(d, reply == kNak ? 0 : cfg_.device);           // yiaddr
    put32(d, cfg_.gateway);                              // siaddr
    put32(d, 0);                                         // giaddr
    d.insert(d.end(), m.begin() + 28, m.begin() + 44);   // chaddr
    d.resize(236, 0);                                    // sname, file
    put32(d, kDhcpMagic);
    d.insert(d.end(), {53, 1, reply, 54, 4});
    put32(d, cfg_.gateway);
    if (reply != kNak) {
        d.insert(d.end(), {51, 4});
        put32(d, cfg_.lease_seconds);
        d.insert(d.end(), {1, 4});
        put32(d, cfg_.netmask);
        d.insert(d.end(), {3, 4});
        put32(d, cfg_.gateway);
    }
    d.push_back(255);
    d.resize(std::max<size_t>(d.size(), 300), 0);  // BOOTP's minimum

    std::vector<uint8_t> u;
    put16(u, kDhcpServer);
    put16(u, kDhcpClient);
    put16(u, static_cast<uint16_t>(8 + d.size()));
    put16(u, 0);
    u.insert(u.end(), d.begin(), d.end());
    const uint16_t sum = checksum(u, pseudo(cfg_.gateway, 0xFFFFFFFF, kUdp, u.size()));
    set16(u, 6, sum == 0 ? 0xFFFF : sum);
    // to the broadcast address: the device has no address to be sent to until it accepts this one
    const Ip dst = 0xFFFFFFFF;
    send_ip(dst, kUdp, u, kBroadcastMac);
    switch (reply) {
        case kOffer:
            ++counts_.offers;
            break;
        case kAckMsg:
            ++counts_.acks;
            leased_ = true;
            break;
        case kNak:
            ++counts_.naks;
            break;
        default:
            break;
    }
}

void Gateway::icmp(Ip src, std::span<const uint8_t> m) {
    if (m.size() < 8 || checksum(m) != 0) {
        ++counts_.malformed;
        return;
    }
    if (m[0] != 8 || !device_mac_) {  // only echo requests
        ++counts_.ignored;
        return;
    }
    std::vector<uint8_t> r(m.begin(), m.end());
    r[0] = 0;  // echo reply
    set16(r, 2, 0);
    set16(r, 2, checksum(r));
    send_ip(src, kIcmp, r, *device_mac_);
    ++counts_.echoes;
}

void Gateway::send_ip(Ip dst, uint8_t protocol, std::span<const uint8_t> payload, const Mac& dst_mac) {
    std::vector<uint8_t> f(dst_mac.begin(), dst_mac.end());
    f.insert(f.end(), cfg_.mac.begin(), cfg_.mac.end());
    put16(f, kEtherIpv4);
    const size_t ip_at = f.size();
    f.push_back(0x45);
    f.push_back(0);
    put16(f, static_cast<uint16_t>(20 + payload.size()));
    put16(f, ip_id_++);
    put16(f, 0x4000);  // don't fragment
    f.push_back(64);
    f.push_back(protocol);
    put16(f, 0);
    put32(f, cfg_.gateway);
    put32(f, dst);
    set16(f, ip_at + 10, checksum(std::span<const uint8_t>(f).subspan(ip_at, 20)));
    f.insert(f.end(), payload.begin(), payload.end());
    if (f.size() < 60) {
        f.resize(60, 0);
    }
    if (to_device) to_device(f);
}

void Gateway::send_segment(const Tcp& c, uint32_t seq, uint8_t flags, std::span<const uint8_t> data, bool syn_mss) {
    if (!device_mac_) {
        // whom to send to is not known yet: ask, and the retransmission timer sends this again
        std::vector<uint8_t> f(kBroadcastMac.begin(), kBroadcastMac.end());
        f.insert(f.end(), cfg_.mac.begin(), cfg_.mac.end());
        put16(f, kEtherArp);
        put16(f, 1);
        put16(f, kEtherIpv4);
        f.push_back(6);
        f.push_back(4);
        put16(f, 1);  // request
        f.insert(f.end(), cfg_.mac.begin(), cfg_.mac.end());
        put32(f, cfg_.gateway);
        f.insert(f.end(), 6, 0);
        put32(f, cfg_.device);
        f.resize(60, 0);
        if (to_device) to_device(f);
        return;
    }
    std::vector<uint8_t> s;
    put16(s, c.local_port);
    put16(s, c.remote_port);
    put32(s, seq);
    put32(s, (flags & kAck) ? c.rcv_nxt : 0);
    s.push_back(static_cast<uint8_t>((syn_mss ? 6 : 5) << 4));
    s.push_back(flags);
    put16(s, kOurWindow);
    put16(s, 0);
    put16(s, 0);
    if (syn_mss) {
        s.insert(s.end(), {2, 4});
        put16(s, kOurMss);
    }
    s.insert(s.end(), data.begin(), data.end());
    set16(s, 16, checksum(s, pseudo(cfg_.gateway, cfg_.device, kTcp, s.size())));
    send_ip(cfg_.device, kTcp, s, *device_mac_);
}

void Gateway::send_reset(Ip dst, uint16_t src_port, uint16_t dst_port, uint32_t seq, uint32_t ack, bool with_ack) {
    if (!device_mac_) {
        return;
    }
    std::vector<uint8_t> s;
    put16(s, src_port);
    put16(s, dst_port);
    put32(s, seq);
    put32(s, with_ack ? ack : 0);
    s.push_back(5 << 4);
    s.push_back(static_cast<uint8_t>(kRst | (with_ack ? kAck : 0)));
    put16(s, 0);
    put16(s, 0);
    put16(s, 0);
    set16(s, 16, checksum(s, pseudo(cfg_.gateway, dst, kTcp, s.size())));
    send_ip(dst, kTcp, s, *device_mac_);
    ++counts_.resets;
}

size_t Gateway::established() const {
    return static_cast<size_t>(std::count_if(tcp_.begin(), tcp_.end(),
                                             [](const auto& kv) { return kv.second.state != State::SynSent; }));
}

Gateway::ConnectionId Gateway::connect(uint16_t port, Handlers handlers, double now) {
    const ConnectionId id = next_id_++;
    Tcp c;
    c.local_port = next_port_;
    next_port_ = static_cast<uint16_t>(next_port_ >= 60999 ? 40000 : next_port_ + 1);
    c.remote_port = port;
    next_isn_ += 0x10000;
    c.snd_una = next_isn_;
    c.snd_nxt = next_isn_ + 1;  // the SYN
    c.last_send = now;
    c.handlers = std::move(handlers);
    send_segment(c, c.snd_una, kSyn, {}, true);
    tcp_.emplace(id, std::move(c));
    return id;
}

bool Gateway::send(ConnectionId id, std::span<const uint8_t> bytes, double now) {
    const auto it = tcp_.find(id);
    if (it == tcp_.end() || it->second.fin_wanted) {
        return false;
    }
    it->second.unacked_and_queued.insert(it->second.unacked_and_queued.end(), bytes.begin(), bytes.end());
    transmit(id, it->second, now);
    return true;
}

void Gateway::close(ConnectionId id, double now) {
    const auto it = tcp_.find(id);
    if (it == tcp_.end()) {
        return;
    }
    it->second.fin_wanted = true;
    transmit(id, it->second, now);
}

void Gateway::abort(ConnectionId id) {
    const auto it = tcp_.find(id);
    if (it == tcp_.end()) {
        return;
    }
    const Tcp& c = it->second;
    send_reset(cfg_.device, c.local_port, c.remote_port, c.snd_nxt, 0, false);
    tcp_.erase(it);
}

void Gateway::finish(ConnectionId id) {
    const auto it = tcp_.find(id);
    if (it == tcp_.end()) {
        return;
    }
    std::function<void()> closed = std::move(it->second.handlers.closed);
    tcp_.erase(it);
    if (closed) closed();
}

void Gateway::transmit(ConnectionId id, Tcp& c, double now) {
    (void)id;
    if (c.state != State::Established && c.state != State::FinSent) {
        return;  // data waits for the handshake
    }
    const uint32_t outstanding = c.snd_nxt - c.snd_una - (c.fin_sent ? 1u : 0u);  // data bytes in flight
    size_t sent = outstanding;
    std::vector<uint8_t> chunk;
    while (sent < c.unacked_and_queued.size() && sent < c.window) {
        const size_t n = std::min({size_t{c.mss}, c.unacked_and_queued.size() - sent, size_t{c.window} - sent});
        chunk.assign(c.unacked_and_queued.begin() + static_cast<std::ptrdiff_t>(sent),
                     c.unacked_and_queued.begin() + static_cast<std::ptrdiff_t>(sent + n));
        send_segment(c, c.snd_nxt, kAck | kPsh, chunk);
        c.snd_nxt += static_cast<uint32_t>(n);
        sent += n;
        c.last_send = now;
    }
    if (c.fin_wanted && !c.fin_sent && sent == c.unacked_and_queued.size()) {
        send_segment(c, c.snd_nxt, kFin | kAck, {});
        c.snd_nxt += 1;
        c.fin_sent = true;
        c.state = State::FinSent;
        c.last_send = now;
    }
}

void Gateway::tcp(Ip src, std::span<const uint8_t> s, double now) {
    const size_t offset = (size_t{s[12]} >> 4) * 4;
    if (offset < 20 || offset > s.size()) {
        ++counts_.malformed;
        return;
    }
    const uint16_t sport = be16(s, 0), dport = be16(s, 2);
    const uint32_t seq = be32(s, 4), ack = be32(s, 8);
    const uint8_t flags = s[13];
    const std::span<const uint8_t> data = s.subspan(offset);

    auto it = std::find_if(tcp_.begin(), tcp_.end(), [&](const auto& kv) {
        return kv.second.local_port == dport && kv.second.remote_port == sport;
    });
    if (it == tcp_.end()) {
        // nothing behind the gateway: a SYN to it, or anything else, is refused
        if (!(flags & kRst)) {
            const uint32_t len = static_cast<uint32_t>(data.size()) + ((flags & kSyn) ? 1 : 0) + ((flags & kFin) ? 1 : 0);
            if (flags & kAck) {
                send_reset(src, dport, sport, ack, 0, false);
            } else {
                send_reset(src, dport, sport, 0, seq + len, true);
            }
        }
        return;
    }
    const ConnectionId id = it->first;
    Tcp& c = it->second;
    if (flags & kRst) {
        finish(id);
        return;
    }
    c.window = be16(s, 14);

    if (c.state == State::SynSent) {
        if ((flags & (kSyn | kAck)) != (kSyn | kAck) || ack != c.snd_nxt) {
            ++counts_.ignored;
            return;
        }
        c.rcv_nxt = seq + 1;
        c.snd_una = ack;
        for (size_t at = 20; at < offset;) {  // the device's MSS, if it says
            const uint8_t kind = s[at];
            if (kind == 0) break;
            if (kind == 1) {
                ++at;
                continue;
            }
            if (at + 1 >= offset || s[at + 1] < 2 || at + s[at + 1] > offset) break;
            if (kind == 2 && s[at + 1] == 4) c.mss = std::min<uint16_t>(be16(s, at + 2), kOurMss);
            at += s[at + 1];
        }
        c.state = State::Established;
        c.retries = 0;
        send_segment(c, c.snd_nxt, kAck, {});
        if (c.handlers.connected) c.handlers.connected();
        transmit(id, c, now);
        return;
    }

    if ((flags & kAck) && after(ack, c.snd_una) && !after(ack, c.snd_nxt)) {
        uint32_t acked = ack - c.snd_una;
        if (c.fin_sent && ack == c.snd_nxt) {
            --acked;  // our FIN is acknowledged too
        }
        const size_t drop = std::min<size_t>(acked, c.unacked_and_queued.size());
        c.unacked_and_queued.erase(c.unacked_and_queued.begin(),
                                   c.unacked_and_queued.begin() + static_cast<std::ptrdiff_t>(drop));
        c.snd_una = ack;
        c.retries = 0;
        c.last_send = now;
    }
    bool respond = false;
    if (!data.empty()) {
        if (seq == c.rcv_nxt && !c.peer_fin) {
            c.rcv_nxt += static_cast<uint32_t>(data.size());
            if (c.handlers.data) {
                c.handlers.data(data);
                if (tcp_.find(id) == tcp_.end()) {
                    return;  // the handler aborted it
                }
            }
        }
        respond = true;  // in order or not, say what is wanted next
    }
    if ((flags & kFin) && seq + static_cast<uint32_t>(data.size()) == c.rcv_nxt && !c.peer_fin) {
        c.rcv_nxt += 1;
        c.peer_fin = true;
        respond = true;
        c.fin_wanted = true;  // a forward's far side closing closes it
        if (c.handlers.closed) {
            std::function<void()> closed = std::move(c.handlers.closed);
            c.handlers.closed = nullptr;
            closed();
        }
    }
    const auto still = tcp_.find(id);
    if (still == tcp_.end()) {
        return;
    }
    if (respond) {
        send_segment(c, c.snd_nxt, kAck, {});
    }
    transmit(id, c, now);
    if (c.fin_sent && c.snd_una == c.snd_nxt && c.peer_fin) {
        finish(id);  // both FINs acknowledged
    }
}

void Gateway::tick(double now) {
    std::vector<ConnectionId> dead;
    for (auto& [id, c] : tcp_) {
        const bool waiting = c.state == State::SynSent || c.snd_una != c.snd_nxt;
        if (!waiting || now - c.last_send < cfg_.retransmit_seconds) {
            continue;
        }
        if (++c.retries > cfg_.max_retransmits) {
            dead.push_back(id);
            continue;
        }
        c.last_send = now;
        if (c.state == State::SynSent) {
            send_segment(c, c.snd_una, kSyn, {}, true);
            continue;
        }
        // go back to the oldest unacknowledged byte: one segment, or the FIN if that is all that is left
        const size_t n = std::min({size_t{c.mss}, c.unacked_and_queued.size(),
                                   size_t{c.snd_nxt - c.snd_una - (c.fin_sent ? 1u : 0u)}});
        if (n > 0) {
            std::vector<uint8_t> chunk(c.unacked_and_queued.begin(),
                                       c.unacked_and_queued.begin() + static_cast<std::ptrdiff_t>(n));
            send_segment(c, c.snd_una, kAck | kPsh, chunk);
        } else if (c.fin_sent) {
            send_segment(c, c.snd_nxt - 1, kFin | kAck, {});
        }
    }
    for (ConnectionId id : dead) {  // the device stopped answering: reset it, and tell the side that opened it
        const auto it = tcp_.find(id);
        std::function<void()> closed = std::move(it->second.handlers.closed);
        send_reset(cfg_.device, it->second.local_port, it->second.remote_port, it->second.snd_nxt, 0, false);
        tcp_.erase(it);
        if (closed) closed();
    }
}

}  // namespace sim::host::net
