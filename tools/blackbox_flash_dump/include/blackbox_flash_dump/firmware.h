// The two commands this tool sends to the box's own firmware, at 115200 baud: what are you, and restart into the
// chip's ROM bootloader.
//
// Two programs in flash may answer. The application controls the valves. The vendor's loader runs at every reset and
// stays only if there is no application or it trapped; it knows just these two commands, and says why it stayed.
//
// A command is a letter, a body, and the 16-bit sum that makes all its bytes add up to 0, low byte first; a ping has no
// sum. The letter that restarts also WRITES THE SETTINGS, with another number after it. So the frame is a constant here
// and not built from parts.
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "blackbox_flash_dump/line.h"

namespace blackbox_flash_dump {

inline constexpr unsigned kFirmwareBaud = 115200;

inline constexpr std::array<uint8_t, 2> kPing{0x50, 0x01};
inline constexpr std::array<uint8_t, 7> kRestart{0x57, 0x01, 0xFF, 0x00, 0x00, 0xA9, 0xFE};

struct PingReply {
    uint8_t status = 0;
    uint8_t firmware = 0;
    // Only a reply of the full length has these.
    std::optional<uint8_t> hardware;
    std::optional<uint16_t> serial;
    // The adapter hands us back what we send.
    bool echo = false;
    // Why the vendor's loader has not started the application; empty if the application answered.
    std::string stayed;
};

// The reply in what came after a ping, or nothing if there is no valid one.
std::optional<PingReply> parse_ping(std::span<const uint8_t> received);

// Throws DumpError if nothing valid comes back in `tries`.
PingReply ping(byte_stream::ByteStream& line, std::chrono::milliseconds timeout = std::chrono::milliseconds{500},
               unsigned tries = 10);

// Asks for the restart and returns once it is acknowledged; the reset follows half a second later. NOTHING CONTROLS THE
// VALVES from then until the next power cycle. Throws DumpError if it is refused or not acknowledged. The string is why
// the application was not running, if it was not.
std::string restart_into_bootloader(byte_stream::ByteStream& line,
                                    std::chrono::milliseconds timeout = std::chrono::milliseconds{1000});

}  // namespace blackbox_flash_dump
