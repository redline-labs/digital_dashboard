// Host sockets through a Forwarder to a fake device on the gateway's far side, over loopback.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "fake_device.h"
#include "mctest/test.h"
#include "net/forwarder.h"

using namespace sim::host::net;
using namespace sim::host::net::test;

namespace {

constexpr Ip kDev = ip(10, 0, 2, 15), kGw = ip(10, 0, 2, 2);

// A device that accepts on one port and answers each request with "re:" + it, then closes.
struct EchoDevice {
    Gateway& gw;
    uint16_t port;
    uint32_t seq = 9000;
    std::vector<std::vector<uint8_t>> inbox;
    void step(double now) {
        auto frames = std::move(inbox);
        inbox.clear();
        for (const auto& f : frames) {
            const Seen s{f};
            if (s.ethertype() != 0x0800 || s.proto() != 6 || s.dport() != port) continue;
            const uint8_t fl = s.flags();
            if (fl & 0x02) {  // SYN: SYN-ACK
                gw.from_device(tcp_frame(kDev, kGw, port, s.sport(), seq, s.seq() + 1, 0x12), now);
                ++seq;
            } else if (!s.data().empty()) {
                std::vector<uint8_t> answer = {'r', 'e', ':'};
                answer.insert(answer.end(), s.data().begin(), s.data().end());
                const uint32_t ack = s.seq() + static_cast<uint32_t>(s.data().size());
                gw.from_device(tcp_frame(kDev, kGw, port, s.sport(), seq, ack, 0x19, answer), now);  // with FIN
                seq += static_cast<uint32_t>(answer.size()) + 1;
            }
        }
    }
};

int dial(uint16_t port) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

}  // namespace

TEST(forwarder_parses_port_pairs) {
    const auto ok = parse_forwards("8080:80,5017:5017");
    CHECK(ok && ok->size() == 2 && (*ok)[0].host_port == 8080 && (*ok)[0].device_port == 80 &&
          (*ok)[1].device_port == 5017);
    CHECK(parse_forwards("") && parse_forwards("")->empty());
    CHECK(parse_forwards("0:80") && (*parse_forwards("0:80"))[0].host_port == 0);  // any free port
    for (const char* bad : {"80", "8080:", ":80", "8080:0", "8080:65536", "a:80", "8080:80,", "8080:80,,1:2",
                            "8080:80:1", " 8080:80", "-1:80"}) {
        CHECK(!parse_forwards(bad));
    }
}

TEST(forwarder_carries_a_host_connection_to_the_device_and_back) {
    Gateway gw;
    EchoDevice dev{gw, 80, 9000, {}};
    gw.to_device = [&dev](std::span<const uint8_t> f) { dev.inbox.emplace_back(f.begin(), f.end()); };
    gw.from_device(udp_frame(0, 0xFFFFFFFF, 68, 67, dhcp_message(1)), 0);  // the gateway learns the device's MAC
    dev.inbox.clear();

    Forwarder fwd(gw, {{0, 80}});
    const uint16_t port = fwd.bound_ports().at(0);
    CHECK(port != 0);
    const int fd = dial(port);
    CHECK(fd >= 0);
    const std::string hello = "hello";
    CHECK_EQ(::send(fd, hello.data(), hello.size(), 0), ssize_t(hello.size()));

    std::string got;
    double now = 0;
    for (int k = 0; k < 400; ++k) {
        now += 0.005;
        fwd.poll(now);
        dev.step(now);
        char buf[64];
        const ssize_t n = recv(fd, buf, sizeof buf, MSG_DONTWAIT);
        if (n > 0) got.append(buf, size_t(n));
        if (n == 0) break;  // the device closed, and so did the forward
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(got == "re:hello");
    ::close(fd);
    for (int k = 0; k < 20; ++k) fwd.poll(now += 0.01);
    CHECK_EQ(fwd.open_connections(), size_t{0});
}

TEST(forwarder_closes_the_host_socket_when_the_device_refuses) {
    Gateway gw;
    std::vector<std::vector<uint8_t>> to_dev;
    gw.to_device = [&to_dev](std::span<const uint8_t> f) { to_dev.emplace_back(f.begin(), f.end()); };
    gw.from_device(udp_frame(0, 0xFFFFFFFF, 68, 67, dhcp_message(1)), 0);
    Forwarder fwd(gw, {{0, 81}});
    const int fd = dial(fwd.bound_ports().at(0));
    CHECK(fd >= 0);
    bool eof = false;
    for (int k = 0; k < 200 && !eof; ++k) {
        fwd.poll(0.01 * k);
        for (const auto& f : to_dev) {
            const Seen s{f};
            if (s.ethertype() == 0x0800 && s.proto() == 6 && (s.flags() & 0x02)) {  // refuse the SYN
                gw.from_device(tcp_frame(kDev, kGw, 81, s.sport(), 0, s.seq() + 1, 0x14), 0.01 * k);
            }
        }
        to_dev.clear();
        char c;
        const ssize_t n = recv(fd, &c, 1, MSG_DONTWAIT);
        eof = n == 0 || (n < 0 && errno == ECONNRESET);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(eof);
    CHECK_EQ(fwd.open_connections(), size_t{0});
    ::close(fd);
}

TEST(forwarder_refuses_a_port_already_taken) {
    Gateway gw;
    Forwarder first(gw, {{0, 80}});
    bool threw = false;
    try {
        Forwarder second(gw, {{first.bound_ports().at(0), 80}});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
}
