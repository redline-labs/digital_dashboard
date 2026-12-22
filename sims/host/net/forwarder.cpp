#include "net/forwarder.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <cstring>
#include <stdexcept>

#include <spdlog/spdlog.h>

namespace sim::host::net {

namespace {

bool non_blocking(int fd) {
    const int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

// EAGAIN and EWOULDBLOCK may differ under POSIX, and are the same value on Linux and macOS, where -Wlogical-op takes the
// two-value test for a mistake.
bool would_block(int error) {
#if EAGAIN == EWOULDBLOCK
    return error == EAGAIN;
#else
    return error == EAGAIN || error == EWOULDBLOCK;
#endif
}

std::optional<uint16_t> port_of(std::string_view text) {
    unsigned v = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
    if (ec != std::errc{} || end != text.data() + text.size() || v > 65535) {
        return std::nullopt;
    }
    return static_cast<uint16_t>(v);
}

}  // namespace

std::optional<std::vector<Forward>> parse_forwards(const std::string& text) {
    std::vector<Forward> rules;
    std::string_view rest = text;
    while (!rest.empty()) {
        const size_t comma = rest.find(',');
        const std::string_view item = rest.substr(0, comma);
        rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
        const size_t colon = item.find(':');
        if (colon == std::string_view::npos) {
            return std::nullopt;
        }
        const auto host = port_of(item.substr(0, colon));
        const auto device = port_of(item.substr(colon + 1));
        if (!host || !device || *device == 0) {
            return std::nullopt;
        }
        rules.push_back({*host, *device});
        if (comma != std::string_view::npos && rest.empty()) {
            return std::nullopt;  // a trailing comma
        }
    }
    return rules;
}

Forwarder::Forwarder(Gateway& gateway, std::vector<Forward> rules, const std::string& bind_address)
    : gw_(gateway) {
    for (const Forward& r : rules) {
        Listener l;
        l.rule = r;
        l.fd = socket(AF_INET, SOCK_STREAM, 0);
        const int yes = 1;
        setsockopt(l.fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(r.host_port);
        if (inet_pton(AF_INET, bind_address.c_str(), &a.sin_addr) != 1 || l.fd < 0 ||
            bind(l.fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0 || listen(l.fd, 8) != 0 ||
            !non_blocking(l.fd)) {
            const std::string why = std::strerror(errno);
            if (l.fd >= 0) ::close(l.fd);
            for (Listener& done : listeners_) ::close(done.fd);
            listeners_.clear();
            throw std::runtime_error("cannot listen on " + bind_address + ":" + std::to_string(r.host_port) +
                                     ": " + why);
        }
        socklen_t len = sizeof a;
        getsockname(l.fd, reinterpret_cast<sockaddr*>(&a), &len);
        l.bound = ntohs(a.sin_port);
        SPDLOG_INFO("forwarding {}:{} to the device's port {}", bind_address, l.bound, r.device_port);
        listeners_.push_back(l);
    }
}

Forwarder::~Forwarder() {
    for (Listener& l : listeners_) ::close(l.fd);
    for (auto& [fd, c] : conns_) {
        if (!c.gone) gw_.abort(c.id);
        ::close(fd);
    }
}

std::vector<uint16_t> Forwarder::bound_ports() const {
    std::vector<uint16_t> ports;
    for (const Listener& l : listeners_) ports.push_back(l.bound);
    return ports;
}

void Forwarder::drop(int fd) {
    const auto it = conns_.find(fd);
    if (it == conns_.end()) return;
    if (!it->second.gone) gw_.abort(it->second.id);
    ::close(fd);
    conns_.erase(it);
}

void Forwarder::poll(double now) {
    for (const Listener& l : listeners_) {
        for (;;) {
            const int fd = accept(l.fd, nullptr, nullptr);
            if (fd < 0) break;
            if (!non_blocking(fd)) {
                ::close(fd);
                continue;
            }
#ifdef SO_NOSIGPIPE
            const int yes = 1;
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes);
#endif
            Conn& c = conns_[fd];
            c.fd = fd;
            Gateway::Handlers h;
            h.data = [this, fd](std::span<const uint8_t> bytes) {
                const auto it = conns_.find(fd);
                if (it != conns_.end()) it->second.to_host.insert(it->second.to_host.end(), bytes.begin(), bytes.end());
            };
            h.closed = [this, fd] {
                const auto it = conns_.find(fd);
                if (it == conns_.end()) return;
                it->second.device_closed = true;
            };
            c.id = gw_.connect(l.rule.device_port, std::move(h), now);
        }
    }

    std::vector<int> finished;
    for (auto& [fd, c] : conns_) {
        if (!c.host_eof && !c.device_closed) {
            uint8_t buf[16384];
            const ssize_t n = recv(fd, buf, sizeof buf, 0);
            if (n > 0) {
                if (!gw_.send(c.id, std::span<const uint8_t>(buf, static_cast<size_t>(n)), now)) {
                    finished.push_back(fd);
                    continue;
                }
            } else if (n == 0) {
                c.host_eof = true;
                gw_.close(c.id, now);
            } else if (!would_block(errno)) {
                finished.push_back(fd);
                continue;
            }
        }
        while (!c.to_host.empty()) {
#ifdef MSG_NOSIGNAL
            const int send_flags = MSG_NOSIGNAL;
#else
            const int send_flags = 0;
#endif
            const ssize_t n = ::send(fd, c.to_host.data(), c.to_host.size(), send_flags);
            if (n > 0) {
                c.to_host.erase(c.to_host.begin(), c.to_host.begin() + n);
            } else {
                if (n < 0 && !would_block(errno)) finished.push_back(fd);
                break;
            }
        }
        if (c.device_closed && c.to_host.empty()) {
            finished.push_back(fd);
        }
    }
    gw_.tick(now);
    for (int fd : finished) {
        const auto it = conns_.find(fd);
        if (it == conns_.end()) continue;
        if (it->second.device_closed) {
            gw_.close(it->second.id, now);  // a FIN back if one has not gone; the gateway forgets it once acknowledged
            it->second.gone = true;
        }
        drop(fd);
    }
}

}  // namespace sim::host::net
