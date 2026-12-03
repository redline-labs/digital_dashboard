// The firmware's Ethernet, on the vendor's image: it takes its MAC address from the board's EEPROM, brings the MAC up
// through the PHY, and asks for an address with DHCP -- a broadcast DISCOVER from that MAC, UDP from port 68 to 67.
// Each of the EEPROM, the PHY and the I2C controller's read once kept it off the wire. Slow; skipped without
// BD992_TIMG.
#include <cstdlib>
#include <memory>
#include <vector>

#include "bd992/board/bd992.h"
#include "mctest/test.h"
#include "net/gateway.h"
#include "net/link.h"

using namespace sim;

namespace {

bool is_dhcp_discover(const std::vector<uint8_t>& f) {
    if (f.size() < 14 + 20 + 8 + 240) {
        return false;
    }
    const bool broadcast = f[0] == 0xFF && f[1] == 0xFF && f[2] == 0xFF && f[3] == 0xFF && f[4] == 0xFF && f[5] == 0xFF;
    const bool ipv4_udp = f[12] == 0x08 && f[13] == 0x00 && f[23] == 17;
    const size_t udp = 14 + size_t{f[14] & 0x0Fu} * 4;
    const bool ports = f[udp] == 0 && f[udp + 1] == 68 && f[udp + 2] == 0 && f[udp + 3] == 67;
    return broadcast && ipv4_udp && ports && f[udp + 8] == 1;  // BOOTREQUEST
}

}  // namespace

TEST(bd992_ethernet_takes_its_mac_from_the_eeprom_and_asks_for_an_address) {
    const char* path = std::getenv("BD992_TIMG");
    if (!path || !*path) {
        mctest::skip("BD992_TIMG not set");
        return;
    }
    bd992::Board b;
    b.install_file(path);
    CHECK(b.power_on().error == zynq7000::boot::Error::None);
    std::vector<std::vector<uint8_t>> sent;
    b.soc.gem[0]->on_transmit = [&sent](std::span<const uint8_t> f) { sent.emplace_back(f.begin(), f.end()); };
    b.soc.machine.run_until(uint64_t(16 * bd992::kCoreHz));

    // the MAC's first specific address is the EEPROM's, bottom four bytes then top two
    const auto& mac = bd992::kMacs[0];
    CHECK_EQ(b.soc.gem[0]->peek(zynq7000::gem::kSpecAddr1Bot, 4),
             uint32_t{mac[0]} | uint32_t{mac[1]} << 8 | uint32_t{mac[2]} << 16 | uint32_t{mac[3]} << 24);
    CHECK(!sent.empty());
    bool discover = false;
    for (const auto& f : sent) {
        bool from_us = true;
        for (size_t k = 0; k < 6; ++k) {
            from_us = from_us && f[6 + k] == mac[k];
        }
        CHECK(from_us);
        discover = discover || is_dhcp_discover(f);
    }
    CHECK(discover);
}

// Behind a gateway: the firmware takes the address DHCP offers, and a connection to its stream port (5017,
// bd992_bridge's) is accepted -- the round trip a node on the host makes through `serve --forward`. A connection
// made before the port listens is refused with a reset, so it is tried again.
TEST(bd992_ethernet_leases_an_address_and_accepts_on_its_stream_port) {
    const char* path = std::getenv("BD992_TIMG");
    if (!path || !*path) {
        mctest::skip("BD992_TIMG not set");
        return;
    }
    bd992::Board b;
    b.install_file(path);
    CHECK(b.power_on().error == zynq7000::boot::Error::None);
    sim::host::net::Gateway gw;
    auto link = std::make_shared<sim::host::net::Link>(
        gw, b.soc.machine, [&b](std::span<const uint8_t> f) { return b.soc.gem[0]->receive(f); });
    b.soc.machine.add(link);
    b.soc.gem[0]->on_transmit = [&link](std::span<const uint8_t> f) { link->from_mac(f); };

    double t = 0;
    auto run_for = [&](double seconds) {
        for (const double until = t + seconds; t < until;) {
            t += 0.1;
            b.soc.machine.run_until(uint64_t(t * bd992::kCoreHz));
        }
    };
    while (t < 30 && !gw.leased()) {
        run_for(0.5);
    }
    CHECK(gw.leased());
    CHECK(gw.device_mac() == bd992::kMacs[0]);

    bool connected = false, refused = false;
    while (t < 60 && !connected) {
        refused = false;
        sim::host::net::Gateway::Handlers h;
        h.connected = [&connected] { connected = true; };
        h.closed = [&refused] { refused = true; };
        gw.connect(5017, h, link->seconds());
        for (int k = 0; k < 30 && !connected && !refused; ++k) {
            run_for(0.1);
        }
    }
    CHECK(connected);
    CHECK_EQ(gw.connections(), size_t{1});
}
