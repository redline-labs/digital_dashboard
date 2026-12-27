#include "blackbox_flash_dump/firmware.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>

namespace blackbox_flash_dump {

namespace {

constexpr size_t kPingReplySize = 9;     // 50 01 status firmware hardware serial:16 sum:16
constexpr size_t kRestartReplySize = 5;  // 57 01 status sum:16

bool starts_with(std::span<const uint8_t> bytes, std::span<const uint8_t> prefix) {
    return bytes.size() >= prefix.size() && std::ranges::equal(bytes.first(prefix.size()), prefix);
}

bool sum_holds(std::span<const uint8_t> bytes) {
    if (bytes.size() < 5) {
        return false;
    }
    unsigned sum = 0;
    for (const uint8_t b : bytes.first(bytes.size() - 2)) {
        sum += b;
    }
    sum += bytes[bytes.size() - 2] + 256u * bytes[bytes.size() - 1];
    return (sum & 0xFFFF) == 0;
}

// The third byte of the vendor loader's replies. It keeps this over a reset.
std::string stayed_because(uint8_t status) {
    switch (status) {
        case 0x14: return "no application in flash";
        case 0x15: return "trap: SR1";
        case 0x16: return "trap: undefined opcode";
        case 0x17: return "trap: access error";
        case 0x18: return "trap: protection fault";
        case 0x19: return "trap: illegal word access";
        default: return {};
    }
}

// The third byte of the application's, when it is not 5.
std::string refused_because(uint8_t status) {
    switch (status) {
        case 10: return "unknown command";
        case 11: return "bad checksum";
        case 12: return "unknown setting";
        case 13: return "incomplete";
        default: return {};
    }
}

}  // namespace

std::optional<PingReply> parse_ping(std::span<const uint8_t> received) {
    const auto parse = [](std::span<const uint8_t> reply, bool echo) -> std::optional<PingReply> {
        const bool whole = reply.size() == kPingReplySize && starts_with(reply, kPing);
        const std::string stayed = whole ? stayed_because(reply[2]) : std::string{};
        // The vendor's loader never gives this one reply's sum its start value, so what it sends there means nothing.
        if (!sum_holds(reply) && stayed.empty()) {
            return std::nullopt;
        }
        PingReply out;
        out.status = reply[2];
        out.firmware = reply[3];
        if (whole) {
            out.hardware = reply[4];
            out.serial = static_cast<uint16_t>(reply[5] | reply[6] << 8);
        }
        out.echo = echo;
        out.stayed = stayed;
        return out;
    };
    // As it is first: a reply begins with the same two bytes as the ping, so it looks like an echo.
    if (auto reply = parse(received, false)) {
        return reply;
    }
    return starts_with(received, kPing) ? parse(received.subspan(kPing.size()), true) : std::nullopt;
}

PingReply ping(byte_stream::ByteStream& line, std::chrono::milliseconds timeout, unsigned tries) {
    std::vector<uint8_t> last;
    for (unsigned k = 0; k < tries; k++) {
        discard(line, std::chrono::milliseconds{0}, timeout);
        send(line, kPing);
        const std::vector<uint8_t> received = collect(line, 128, timeout);
        if (const auto reply = parse_ping(received)) {
            return *reply;
        }
        if (!received.empty()) {
            last = received;
        }
    }
    if (std::ranges::equal(last, kPing)) {
        // With its 12 V off the unit sends our bytes straight back; with it on it does not.
        throw DumpError("only our own echo came back: the unit has no 12 V supply (USB alone does not run it)");
    }
    throw DumpError(fmt::format("no valid reply after {} tries; the last bytes were {}. The ROM bootloader does not "
                                "answer a ping: after --enter, power-cycle first",
                                tries, hex(last)));
}

std::string restart_into_bootloader(byte_stream::ByteStream& line, std::chrono::milliseconds timeout) {
    discard(line, std::chrono::milliseconds{0}, timeout);
    send(line, kRestart);
    const std::vector<uint8_t> received = collect(line, 128, timeout);
    std::span<const uint8_t> reply = received;
    if (starts_with(reply, kRestart)) {
        reply = reply.subspan(kRestart.size());
    }
    // The line glitches as the chip resets, so a stray 00 may follow.
    reply = reply.first(std::min(reply.size(), kRestartReplySize));
    if (reply.size() != kRestartReplySize || !starts_with(reply, std::span(kRestart).first(2)) || !sum_holds(reply)) {
        throw DumpError("the firmware did not acknowledge the restart: " + hex(received));
    }
    if (const std::string refused = refused_because(reply[2]); !refused.empty()) {
        throw DumpError("the firmware refused the restart: " + refused);
    }
    // The vendor's loader restarts as well, but its status is still why it stayed.
    return stayed_because(reply[2]);
}

}  // namespace blackbox_flash_dump
