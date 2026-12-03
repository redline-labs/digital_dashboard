// The device's side of the wire for the gateway tests: frames built here from the RFCs, with their own checksum,
// so that a mistake in the gateway's framing is not mirrored by the test that checks it.
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "net/gateway.h"

namespace sim::host::net::test {

inline constexpr Mac kDeviceMac{0x02, 0x00, 0x5E, 0x10, 0x00, 0x01};

inline uint16_t sum16(const std::vector<uint8_t>& b, uint32_t s = 0) {
    for (size_t k = 0; k < b.size(); ++k) s += (k % 2 == 0) ? uint32_t{b[k]} << 8 : b[k];
    while (s > 0xFFFF) s = (s & 0xFFFF) + (s >> 16);
    return static_cast<uint16_t>(~s & 0xFFFF);
}

inline void add16(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>(v >> 8));
    b.push_back(static_cast<uint8_t>(v));
}
inline void add32(std::vector<uint8_t>& b, uint32_t v) {
    add16(b, v >> 16);
    add16(b, v & 0xFFFF);
}
inline uint16_t rd16(std::span<const uint8_t> b, size_t at) {
    return static_cast<uint16_t>(b[at] << 8 | b[at + 1]);
}
inline uint32_t rd32(std::span<const uint8_t> b, size_t at) {
    return uint32_t{rd16(b, at)} << 16 | rd16(b, at + 2);
}

inline uint32_t pseudo_sum(Ip src, Ip dst, uint8_t proto, size_t len) {
    return (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + proto + static_cast<uint32_t>(len);
}

// An Ethernet + IPv4 frame from the device.
inline std::vector<uint8_t> ip_frame(Ip src, Ip dst, uint8_t proto, const std::vector<uint8_t>& payload,
                                     const Mac& to = {0x02, 0, 0, 0, 0, 0x02}) {
    std::vector<uint8_t> f(to.begin(), to.end());
    f.insert(f.end(), kDeviceMac.begin(), kDeviceMac.end());
    add16(f, 0x0800);
    std::vector<uint8_t> h;
    h.push_back(0x45);
    h.push_back(0);
    add16(h, static_cast<uint32_t>(20 + payload.size()));
    add16(h, 7);
    add16(h, 0x4000);
    h.push_back(64);
    h.push_back(proto);
    add16(h, 0);
    add32(h, src);
    add32(h, dst);
    const uint16_t c = sum16(h);
    h[10] = static_cast<uint8_t>(c >> 8);
    h[11] = static_cast<uint8_t>(c);
    f.insert(f.end(), h.begin(), h.end());
    f.insert(f.end(), payload.begin(), payload.end());
    return f;
}

inline std::vector<uint8_t> udp_frame(Ip src, Ip dst, uint16_t sport, uint16_t dport, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> u;
    add16(u, sport);
    add16(u, dport);
    add16(u, static_cast<uint32_t>(8 + data.size()));
    add16(u, 0);
    u.insert(u.end(), data.begin(), data.end());
    const uint16_t c = sum16(u, pseudo_sum(src, dst, 17, u.size()));
    u[6] = static_cast<uint8_t>(c >> 8);
    u[7] = static_cast<uint8_t>(c);
    return ip_frame(src, dst, 17, u, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
}

inline std::vector<uint8_t> dhcp_message(uint8_t type, std::vector<uint8_t> extra = {}) {
    std::vector<uint8_t> d = {1, 1, 6, 0};
    add32(d, 0xC0FFEE01);  // xid
    add16(d, 0);
    add16(d, 0x8000);  // broadcast flag
    d.resize(28, 0);
    d.insert(d.end(), kDeviceMac.begin(), kDeviceMac.end());
    d.resize(236, 0);
    add32(d, 0x63825363);
    d.insert(d.end(), {53, 1, type});
    d.insert(d.end(), extra.begin(), extra.end());
    d.push_back(255);
    return d;
}

inline std::vector<uint8_t> tcp_frame(Ip src, Ip dst, uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack,
                                      uint8_t flags, const std::vector<uint8_t>& data = {}, uint16_t window = 8192,
                                      bool mss = false) {
    std::vector<uint8_t> t;
    add16(t, sport);
    add16(t, dport);
    add32(t, seq);
    add32(t, ack);
    t.push_back(static_cast<uint8_t>((mss ? 6 : 5) << 4));
    t.push_back(flags);
    add16(t, window);
    add16(t, 0);
    add16(t, 0);
    if (mss) t.insert(t.end(), {2, 4, 0x02, 0x00});  // 512
    t.insert(t.end(), data.begin(), data.end());
    const uint16_t c = sum16(t, pseudo_sum(src, dst, 6, t.size()));
    t[16] = static_cast<uint8_t>(c >> 8);
    t[17] = static_cast<uint8_t>(c);
    return ip_frame(src, dst, 6, t);
}

// What the gateway sent, parsed just enough.
struct Seen {
    std::vector<uint8_t> f;
    uint16_t ethertype() const { return rd16(f, 12); }
    std::span<const uint8_t> ip() const { return std::span<const uint8_t>(f).subspan(14); }
    uint8_t proto() const { return ip()[9]; }
    size_t ihl() const { return size_t{ip()[0] & 0x0Fu} * 4; }
    std::span<const uint8_t> l4() const { return ip().subspan(ihl(), rd16(ip(), 2) - ihl()); }
    // TCP
    uint16_t sport() const { return rd16(l4(), 0); }
    uint16_t dport() const { return rd16(l4(), 2); }
    uint32_t seq() const { return rd32(l4(), 4); }
    uint32_t ack() const { return rd32(l4(), 8); }
    uint8_t flags() const { return l4()[13]; }
    std::span<const uint8_t> data() const { return l4().subspan((size_t{l4()[12]} >> 4) * 4); }
    bool checksums_ok() const {
        const std::vector<uint8_t> h(ip().begin(), ip().begin() + static_cast<std::ptrdiff_t>(ihl()));
        if (sum16(h) != 0) return false;
        const std::vector<uint8_t> p(l4().begin(), l4().end());
        if (proto() == 1) return sum16(p) == 0;
        return sum16(p, pseudo_sum(rd32(ip(), 12), rd32(ip(), 16), proto(), p.size())) == 0;
    }
};

}  // namespace sim::host::net::test
