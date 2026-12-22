#include <random>
#include <string>
#include <vector>

#include "fake_device.h"
#include "mctest/test.h"
#include "net/gateway.h"
#include "net/link.h"

using namespace sim::host::net;
using namespace sim::host::net::test;

namespace {

constexpr Ip kDev = ip(10, 0, 2, 15), kGw = ip(10, 0, 2, 2);

struct Rig {
    Gateway gw;
    std::vector<Seen> out;
    Rig() {
        gw.to_device = [this](std::span<const uint8_t> f) { out.push_back({std::vector<uint8_t>(f.begin(), f.end())}); };
    }
    void in(const std::vector<uint8_t>& f, double now = 0) {
        gw.from_device(f, now);
    }
};

std::vector<uint8_t> arp_request(Ip sender, Ip target) {
    std::vector<uint8_t> f;
    f.reserve(42);
    f.insert(f.end(), 6, 0xFF);
    f.insert(f.end(), kDeviceMac.begin(), kDeviceMac.end());
    add16(f, 0x0806);
    add16(f, 1);
    add16(f, 0x0800);
    f.push_back(6);
    f.push_back(4);
    add16(f, 1);
    f.insert(f.end(), kDeviceMac.begin(), kDeviceMac.end());
    add32(f, sender);
    f.insert(f.end(), 6, 0);
    add32(f, target);
    return f;
}

// the options of a DHCP reply the gateway sent
std::vector<std::pair<uint8_t, std::vector<uint8_t>>> options_of(const Seen& s) {
    const auto d = s.l4().subspan(8);
    std::vector<std::pair<uint8_t, std::vector<uint8_t>>> o;
    for (size_t at = 240; at < d.size() && d[at] != 255;) {
        if (d[at] == 0) {
            ++at;
            continue;
        }
        o.push_back({d[at], std::vector<uint8_t>(d.begin() + static_cast<std::ptrdiff_t>(at + 2),
                                                 d.begin() + static_cast<std::ptrdiff_t>(at + 2 + d[at + 1]))});
        at += 2 + size_t{d[at + 1]};
    }
    return o;
}

std::vector<uint8_t> option(const Seen& s, uint8_t code) {
    for (auto& [c, v] : options_of(s)) {
        if (c == code) return v;
    }
    return {};
}

}  // namespace

TEST(gateway_answers_arp_for_itself_only) {
    Rig r;
    r.in(arp_request(kDev, kGw));
    CHECK_EQ(r.out.size(), size_t{1});
    const auto& f = r.out[0].f;
    CHECK_EQ(rd16(f, 12), 0x0806u);
    CHECK_EQ(rd16(f, 20), 2u);  // reply
    CHECK_EQ(rd32(f, 28), kGw);
    CHECK(std::equal(kDeviceMac.begin(), kDeviceMac.end(), f.begin()));  // to the asker
    CHECK(r.gw.device_mac() == kDeviceMac);
    r.in(arp_request(kDev, ip(10, 0, 2, 99)));
    CHECK_EQ(r.out.size(), size_t{1});  // nobody else is there
}

TEST(gateway_leases_the_one_address_by_dhcp) {
    Rig r;
    r.in(udp_frame(0, 0xFFFFFFFF, 68, 67, dhcp_message(1)));  // DISCOVER
    CHECK_EQ(r.out.size(), size_t{1});
    const Seen& offer = r.out[0];
    CHECK(offer.checksums_ok());
    CHECK_EQ(offer.proto(), 17u);
    CHECK_EQ(rd16(offer.l4(), 2), 68u);
    const auto bootp = offer.l4().subspan(8);
    CHECK_EQ(bootp[0], 2u);
    CHECK_EQ(rd32(bootp, 4), 0xC0FFEE01u);  // the xid echoed
    CHECK_EQ(rd32(bootp, 16), kDev);        // yiaddr
    CHECK(std::equal(kDeviceMac.begin(), kDeviceMac.end(), bootp.begin() + 28));
    CHECK(option(offer, 53) == std::vector<uint8_t>{2});
    CHECK(option(offer, 1) == (std::vector<uint8_t>{255, 255, 255, 0}));
    CHECK(option(offer, 3) == (std::vector<uint8_t>{10, 0, 2, 2}));
    CHECK(option(offer, 54) == (std::vector<uint8_t>{10, 0, 2, 2}));
    CHECK(!r.gw.leased());

    r.in(udp_frame(0, 0xFFFFFFFF, 68, 67, dhcp_message(3, {50, 4, 10, 0, 2, 15, 54, 4, 10, 0, 2, 2})));
    CHECK_EQ(r.out.size(), size_t{2});
    CHECK(option(r.out[1], 53) == std::vector<uint8_t>{5});  // ACK
    CHECK(r.gw.leased());
    // another address: NAK; another server's offer taken: nothing
    r.in(udp_frame(0, 0xFFFFFFFF, 68, 67, dhcp_message(3, {50, 4, 10, 0, 2, 77})));
    CHECK(option(r.out[2], 53) == std::vector<uint8_t>{6});
    CHECK_EQ(rd32(r.out[2].l4().subspan(8), 16), 0u);
    r.in(udp_frame(0, 0xFFFFFFFF, 68, 67, dhcp_message(3, {50, 4, 10, 0, 2, 15, 54, 4, 192, 168, 1, 1})));
    CHECK_EQ(r.out.size(), size_t{3});
    CHECK_EQ(r.gw.counts().acks, uint64_t{1});
    CHECK_EQ(r.gw.counts().naks, uint64_t{1});
}

TEST(gateway_echoes_a_ping) {
    Rig r;
    std::vector<uint8_t> echo = {8, 0, 0, 0, 0x12, 0x34, 0x00, 0x01, 'h', 'i', '!'};
    const uint16_t c = sum16(echo);
    echo[2] = uint8_t(c >> 8);
    echo[3] = uint8_t(c);
    r.in(ip_frame(kDev, kGw, 1, echo));
    CHECK_EQ(r.out.size(), size_t{1});
    CHECK(r.out[0].checksums_ok());
    CHECK_EQ(r.out[0].l4()[0], 0u);  // echo reply
    CHECK_EQ(rd16(r.out[0].l4(), 4), 0x1234u);
    CHECK_EQ(r.out[0].l4()[10], uint8_t('!'));
    CHECK_EQ(rd32(r.out[0].ip(), 16), kDev);
}

TEST(gateway_tcp_to_the_device_both_ways_and_closed) {
    Rig r;
    r.in(arp_request(kDev, kGw));  // the device is known
    r.out.clear();
    bool connected = false, closed = false;
    std::string got;
    Gateway::Handlers h;
    h.connected = [&] { connected = true; };
    h.data = [&](std::span<const uint8_t> d) { got.append(d.begin(), d.end()); };
    h.closed = [&] { closed = true; };
    const auto id = r.gw.connect(80, h, 0);
    CHECK_EQ(r.out.size(), size_t{1});
    const Seen syn = r.out[0];
    CHECK(syn.checksums_ok());
    CHECK_EQ(syn.flags(), 0x02u);
    CHECK_EQ(syn.dport(), 80u);
    CHECK_EQ(syn.l4()[12] >> 4, 6);  // with an MSS option
    CHECK(r.gw.send(id, std::vector<uint8_t>{'G', 'E', 'T'}, 0));
    CHECK_EQ(r.out.size(), size_t{1});  // data waits for the handshake

    const uint16_t gw_port = syn.sport();
    uint32_t dev_seq = 5000;
    r.in(tcp_frame(kDev, kGw, 80, gw_port, dev_seq, syn.seq() + 1, 0x12, {}, 8192, true), 0.01);  // SYN-ACK
    ++dev_seq;
    CHECK(connected);
    CHECK_EQ(r.gw.established(), size_t{1});
    // our ACK, then the queued data
    CHECK_EQ(r.out.size(), size_t{3});
    CHECK_EQ(r.out[1].flags(), 0x10u);
    CHECK_EQ(r.out[1].ack(), dev_seq);
    CHECK(r.out[2].checksums_ok());
    CHECK_EQ(r.out[2].seq(), syn.seq() + 1);
    CHECK(std::string(r.out[2].data().begin(), r.out[2].data().end()) == "GET");

    // the device acknowledges and answers
    r.in(tcp_frame(kDev, kGw, 80, gw_port, dev_seq, syn.seq() + 4, 0x18, {'O', 'K'}), 0.02);
    dev_seq += 2;
    CHECK(got == "OK");
    CHECK_EQ(r.out.back().ack(), dev_seq);
    // out of order: not delivered, and the ACK says what is still wanted
    r.in(tcp_frame(kDev, kGw, 80, gw_port, dev_seq + 10, syn.seq() + 4, 0x18, {'X'}), 0.03);
    CHECK(got == "OK");
    CHECK_EQ(r.out.back().ack(), dev_seq);

    // the device closes: we hear it, FIN back, and once that is acknowledged the connection is gone
    r.in(tcp_frame(kDev, kGw, 80, gw_port, dev_seq, syn.seq() + 4, 0x11), 0.04);
    CHECK(closed);
    const Seen fin = r.out.back();
    CHECK((fin.flags() & 0x01) != 0);
    CHECK_EQ(r.gw.connections(), size_t{1});
    r.in(tcp_frame(kDev, kGw, 80, gw_port, dev_seq + 1, fin.seq() + 1, 0x10), 0.05);
    CHECK_EQ(r.gw.connections(), size_t{0});
}

TEST(gateway_tcp_retransmits_then_gives_up) {
    Rig r;
    r.in(arp_request(kDev, kGw));
    r.out.clear();
    bool closed = false;
    Gateway::Handlers h;
    h.closed = [&] { closed = true; };
    const auto id = r.gw.connect(5017, h, 0);
    const Seen syn = r.out[0];
    r.in(tcp_frame(kDev, kGw, 5017, syn.sport(), 100, syn.seq() + 1, 0x12), 0.0);
    r.gw.send(id, std::vector<uint8_t>(10, 'a'), 0.0);
    const size_t sent = r.out.size();
    const uint32_t data_seq = r.out.back().seq();
    r.gw.tick(0.1);
    CHECK_EQ(r.out.size(), sent);  // not yet due
    r.gw.tick(0.6);
    CHECK_EQ(r.out.size(), sent + 1);
    CHECK_EQ(r.out.back().seq(), data_seq);  // the same bytes again
    CHECK_EQ(r.out.back().data().size(), size_t{10});
    for (int k = 2; k < 20; ++k) r.gw.tick(0.6 * k);
    CHECK(closed);
    CHECK_EQ(r.gw.connections(), size_t{0});
    CHECK((r.out.back().flags() & 0x04) != 0);  // a reset to finish it
}

TEST(gateway_tcp_respects_the_device_window_and_mss) {
    Rig r;
    r.in(arp_request(kDev, kGw));
    r.out.clear();
    const auto id = r.gw.connect(80, {}, 0);
    const Seen syn = r.out[0];
    r.in(tcp_frame(kDev, kGw, 80, syn.sport(), 1, syn.seq() + 1, 0x12, {}, 1000, true), 0);  // MSS 512, window 1000
    r.out.clear();
    r.gw.send(id, std::vector<uint8_t>(3000, 'z'), 0);
    size_t bytes = 0;
    for (const Seen& s : r.out) {
        CHECK(s.data().size() <= 512);
        bytes += s.data().size();
    }
    CHECK_EQ(bytes, size_t{1000});  // the window, and no more
    // the device takes it all and opens up: the rest goes
    r.in(tcp_frame(kDev, kGw, 80, syn.sport(), 2, syn.seq() + 1 + 1000, 0x10, {}, 8192), 0.01);
    bytes = 0;
    for (const Seen& s : r.out) bytes += s.data().size();
    CHECK_EQ(bytes, size_t{3000});
}

TEST(gateway_refuses_connections_out_and_drops_what_is_malformed) {
    Rig r;
    r.in(arp_request(kDev, kGw));
    r.out.clear();
    // the device opening a connection out: reset
    r.in(tcp_frame(kDev, kGw, 33000, 443, 77, 0, 0x02));
    CHECK_EQ(r.out.size(), size_t{1});
    CHECK_EQ(r.out[0].flags(), 0x14u);  // RST|ACK
    CHECK_EQ(r.out[0].ack(), 78u);
    r.out.clear();

    const auto counts = r.gw.counts();
    std::vector<uint8_t> bad = tcp_frame(kDev, kGw, 33000, 443, 77, 0, 0x02);
    bad[14 + 20 + 16] ^= 0xFF;  // TCP checksum
    r.in(bad);
    bad = udp_frame(0, 0xFFFFFFFF, 68, 67, dhcp_message(1));
    bad[14 + 10] ^= 0x01;  // IP header checksum
    r.in(bad);
    bad = udp_frame(0, 0xFFFFFFFF, 68, 67, dhcp_message(1));
    bad[14 + 2] = 0x0F;  // total length past the frame
    r.in(bad);
    r.in(std::vector<uint8_t>(13, 0));  // not even a header
    std::vector<uint8_t> runaway = dhcp_message(1);
    runaway.pop_back();  // no end option
    runaway.insert(runaway.end(), {12, 200, 'x'});  // and an option longer than what is left
    r.in(udp_frame(0, 0xFFFFFFFF, 68, 67, runaway));
    std::vector<uint8_t> arp = arp_request(kDev, kGw);
    arp.resize(14 + 20);
    r.in(arp);
    CHECK(r.out.empty());
    CHECK_EQ(r.gw.counts().malformed, counts.malformed + 6);

    // a fragment, IPv6, and UDP to elsewhere: well formed, and not for anything here
    std::vector<uint8_t> frag = ip_frame(kDev, kGw, 17, std::vector<uint8_t>(16, 0));
    frag[14 + 6] = 0x20;  // more fragments
    frag[14 + 10] = frag[14 + 11] = 0;
    std::vector<uint8_t> h(frag.begin() + 14, frag.begin() + 34);
    const uint16_t c = sum16(h);
    frag[14 + 10] = uint8_t(c >> 8);
    frag[14 + 11] = uint8_t(c);
    r.in(frag);
    std::vector<uint8_t> v6 = arp_request(kDev, kGw);
    v6[12] = 0x86;
    v6[13] = 0xDD;
    r.in(v6);
    r.in(udp_frame(kDev, ip(8, 8, 8, 8), 5000, 53, {1, 2, 3}));
    CHECK(r.out.empty());
    CHECK_EQ(r.gw.counts().ignored, counts.ignored + 3);
}

TEST(gateway_survives_random_frames) {
    Rig r;
    std::mt19937 rng(992);
    const std::vector<uint8_t> seeds[] = {
        arp_request(kDev, kGw),
        udp_frame(0, 0xFFFFFFFF, 68, 67, dhcp_message(1)),
        tcp_frame(kDev, kGw, 80, 40000, 1, 1, 0x12, {1, 2, 3}, 100, true),
    };
    r.gw.connect(80, {}, 0);
    for (int k = 0; k < 20000; ++k) {
        std::vector<uint8_t> f = seeds[k % 3];
        const int edits = 1 + int(rng() % 4);
        for (int e = 0; e < edits; ++e) {
            if (rng() % 5 == 0 && f.size() > 1) {
                f.resize(rng() % f.size());
            } else if (!f.empty()) {
                f[rng() % f.size()] = static_cast<uint8_t>(rng());
            }
        }
        r.gw.from_device(f, 0.001 * k);
        r.gw.tick(0.001 * k);
    }
    CHECK(r.gw.counts().malformed > 1000);
    for (const Seen& s : r.out) {
        if (s.ethertype() == 0x0800) CHECK(s.checksums_ok());  // whatever it answered, it framed correctly
    }
}

namespace {
struct FakeHost final : sim::common::BusHost {
    uint64_t t = 0, asked = sim::kNever;
    uint64_t now() const override { return t; }
    uint64_t hz() const override { return 1'000'000; }
    void reschedule(uint64_t e) override { asked = std::min(asked, e); }
};
}  // namespace

TEST(link_delivers_the_gateways_answer_later_never_inside_the_transmit) {
    FakeHost host;
    Gateway gw;
    std::vector<std::vector<uint8_t>> mac;
    bool in_transmit = false, reentered = false;
    Link link(gw, host, [&](std::span<const uint8_t> f) {
        reentered = reentered || in_transmit;
        mac.emplace_back(f.begin(), f.end());
        return true;
    });
    host.t = 1000;
    in_transmit = true;
    link.from_mac(arp_request(kDev, kGw));
    in_transmit = false;
    CHECK(mac.empty());
    CHECK_EQ(host.asked, uint64_t{1010});  // 10 us of wire
    CHECK_EQ(link.next_event(), uint64_t{1010});
    link.sync(1005);
    CHECK(mac.empty());
    link.sync(1010);
    CHECK_EQ(mac.size(), size_t{1});
    CHECK(!reentered);
    CHECK_EQ(link.next_event(), sim::kNever);  // nothing pending, no connection to tick

    // with a connection open it ticks the gateway, so an unanswered SYN is sent again
    gw.connect(80, {}, link.seconds());
    link.sync(1020);
    mac.clear();
    for (uint64_t t = 1020; t < 2'000'000; t += 10'000) {
        host.t = t;
        link.sync(t);
    }
    size_t syns = 0;
    for (const auto& f : mac) syns += Seen{f}.ethertype() == 0x0800 && Seen{f}.flags() == 0x02;
    CHECK(syns >= 2);
}
