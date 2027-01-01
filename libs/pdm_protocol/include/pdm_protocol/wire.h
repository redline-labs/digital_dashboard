// SPDX-License-Identifier: GPL-3.0-or-later
//
// The frames of the protocol PDM Manager speaks to a unit. An 11-bit identifier
// is a node number and a message type: types 0-7 carry data and are its sequence
// number, the others are requests and the response to them.
//
// Erase and write are missing on purpose: programmer.cpp has them, and nothing
// else can send them.
#ifndef PDM_PROTOCOL_WIRE_H
#define PDM_PROTOCOL_WIRE_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "crc/crc.h"

namespace pdm_protocol::wire
{

using Payload = std::array<uint8_t, 8>;

inline constexpr uint8_t kContinue = 8; // flow control
inline constexpr uint8_t kConnect = 9;
inline constexpr uint8_t kRead = 14;
inline constexpr uint8_t kResponse = 15;

// The unit sends this many data frames, then waits 50 ms for a kContinue.
inline constexpr size_t kBlockFrames = 8;
// Anything shorter arrives inside the response.
inline constexpr size_t kInlineBytes = 2;

enum class Region : uint8_t
{
    Memory = 0, // absolute addresses
    Version = 3,
    Factory = 4,
    Control = 6, // +0 restart, +2 halt, +4 why it halted
    Config = 7,
    Unlock = 12,
};
inline constexpr uint16_t kControlRestart = 0;
inline constexpr uint16_t kControlHalt = 2;
inline constexpr uint16_t kControlReason = 4;
inline constexpr uint16_t kHaltedByComputer = 1; // a reason
inline constexpr uint16_t kUnlockFlags = 6;
inline constexpr uint8_t kUnlocked = 0x02;

// Who talks to whom: the unit listens on rx and answers on tx.
struct Nodes
{
    uint8_t rx = 0;
    uint8_t tx = 0;

    friend constexpr bool operator==(const Nodes&, const Nodes&) = default;
};
inline constexpr Nodes kIdleNodes { 0x3F, 0x3E };    // a unit nobody is connected to
inline constexpr Nodes kSessionNodes { 0x37, 0x36 }; // what PDM Manager assigns

constexpr uint32_t identifier(uint8_t node, uint8_t type)
{
    return (uint32_t { node } << 4) | type;
}

constexpr uint8_t high(uint16_t value)
{
    return static_cast<uint8_t>(value >> 8);
}
constexpr uint8_t low(uint16_t value)
{
    return static_cast<uint8_t>(value);
}
constexpr uint16_t word(uint8_t high_byte, uint8_t low_byte)
{
    return static_cast<uint16_t>((high_byte << 8) | low_byte);
}

constexpr uint16_t crc16(std::span<const uint8_t> bytes)
{
    return crc::compute<crc::kCrc16CcittFalse>(bytes);
}

// --- discovery -----------------------------------------------------------------

// Discovery frames are extended, and their identifier ends in the CRC of the data.
inline constexpr uint32_t kDiscovery = 0x1CF80000;

constexpr uint32_t discovery_identifier(std::span<const uint8_t> data)
{
    return kDiscovery | crc16(data);
}

// Makes every unit send its beacon, also one that is asleep (any frame wakes it,
// so the one that does is lost) or whose configuration turns CAN transmission off.
inline constexpr std::array<uint8_t, 7> kProbe { 3, 0, 0, 0, 0, 0, 0 };

struct Beacon
{
    uint16_t serial = 0;
    Nodes nodes;

    friend constexpr bool operator==(const Beacon&, const Beacon&) = default;
};

// 03 11, serial, nodes, a counter.
constexpr std::optional<Beacon> parse_beacon(uint32_t id, std::span<const uint8_t> data)
{
    if (data.size() != 7 || data[0] != 0x03 || data[1] != 0x11 || id != discovery_identifier(data))
    {
        return std::nullopt;
    }
    return Beacon { .serial = word(data[2], data[3]), .nodes = { data[4], data[5] } };
}

// --- requests ------------------------------------------------------------------

constexpr Payload connect_request(uint16_t serial, Nodes nodes)
{
    Payload payload { 0x00, 0x11, high(serial), low(serial), nodes.rx, nodes.tx };
    const uint16_t sum = crc16(std::span<const uint8_t>(payload).first(6));
    payload[6] = high(sum);
    payload[7] = low(sum);
    return payload;
}

// `session_seconds` is how long the unit then stays connected without hearing
// anything; 0 leaves that as it is.
constexpr Payload read_request(Region region, uint16_t offset, uint16_t length, uint8_t session_seconds)
{
    constexpr uint8_t kFlowControl = 1;
    return { static_cast<uint8_t>(region), 0, high(offset), low(offset), high(length), low(length), kFlowControl,
        session_seconds };
}

// --- responses -----------------------------------------------------------------

struct Response
{
    uint8_t request = 0; // the type it answers
    uint8_t status = 0;
    uint16_t a = 0;
    uint16_t b = 0;
};
inline constexpr uint8_t kStatusLocked = 9;

constexpr std::optional<Response> parse_response(std::span<const uint8_t> data)
{
    if (data.size() < 3)
    {
        return std::nullopt;
    }
    Payload full {};
    std::copy_n(data.begin(), std::min(data.size(), full.size()), full.begin());
    return Response { .request = full[0], .status = full[2], .a = word(full[4], full[5]), .b = word(full[6], full[7]) };
}

} // namespace pdm_protocol::wire

#endif // PDM_PROTOCOL_WIRE_H
