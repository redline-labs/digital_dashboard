#include "blackbox_flash_dump/line.h"

#include <spdlog/fmt/fmt.h>
#include <spdlog/fmt/ranges.h>

#include <algorithm>
#include <array>

namespace blackbox_flash_dump {

using std::chrono::ceil;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

std::vector<uint8_t> collect(byte_stream::ByteStream& line, size_t count, milliseconds timeout) {
    const auto deadline = steady_clock::now() + timeout;
    std::vector<uint8_t> out(count);
    size_t got = 0;
    while (got < count) {
        const auto left = std::max(ceil<milliseconds>(deadline - steady_clock::now()), milliseconds{0});
        const ssize_t n = line.recvSome(std::span(out).subspan(got), static_cast<unsigned>(left.count()));
        if (n < 0) {
            throw DumpError("the serial port is gone");
        }
        // 0 may also be a signal, before the time is up.
        if (n == 0 && steady_clock::now() >= deadline) {
            break;
        }
        got += static_cast<size_t>(n);
    }
    out.resize(got);
    return out;
}

void discard(byte_stream::ByteStream& line, milliseconds quiet, milliseconds limit) {
    const auto deadline = steady_clock::now() + limit;
    std::array<uint8_t, 256> sink{};
    while (line.recvSome(sink, static_cast<unsigned>(quiet.count())) > 0 && steady_clock::now() < deadline) {
    }
}

void send(byte_stream::ByteStream& line, std::span<const uint8_t> bytes) {
    if (!line.sendAll(bytes)) {
        throw DumpError("the serial port is gone");
    }
}

std::string hex(std::span<const uint8_t> bytes) {
    return bytes.empty() ? "(nothing)" : fmt::format("{:02X}", fmt::join(bytes, " "));
}

}  // namespace blackbox_flash_dump
