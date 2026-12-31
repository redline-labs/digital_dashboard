// The parts of an MSCAN that are the same in the MSCAN08 (MC68HC908GZ60) and the S12MSCANV3 (MC9S12P): how a message
// buffer holds a frame, which filter takes it, how long it is on the wire and which transmit buffer goes first.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/can_bus.h"

namespace sim::mscan {

// A message buffer: IDR0-3, DSR0-7, DLR, and a transmit buffer's local priority.
inline constexpr size_t kBufferBytes = 0x10;
inline constexpr size_t kData = 0x04;
inline constexpr size_t kDlr = 0x0C;
inline constexpr size_t kTbpr = 0x0D;

inline constexpr int kTransmitBuffers = 3;

using IdBytes = std::array<uint8_t, 4>;

constexpr IdBytes encode_id(const common::CanFrame& frame) {
    IdBytes idr{};
    if (frame.isExtended) {
        const uint32_t id = frame.id & 0x1FFFFFFF;
        idr[0] = uint8_t(id >> 21);
        idr[1] = uint8_t(((id >> 13) & 0xE0) | 0x18 | ((id >> 15) & 0x07));  // SRR and IDE
        idr[2] = uint8_t(id >> 7);
        idr[3] = uint8_t(((id & 0x7F) << 1) | (frame.isRTR ? 1 : 0));
    } else {
        const uint32_t id = frame.id & 0x7FF;
        idr[0] = uint8_t(id >> 3);
        idr[1] = uint8_t(((id & 7) << 5) | (frame.isRTR ? 0x10 : 0));
    }
    return idr;
}

constexpr void decode_id(std::span<const uint8_t, 4> idr, common::CanFrame& frame) {
    frame.isExtended = (idr[1] & 0x08) != 0;
    if (frame.isExtended) {
        frame.id = (uint32_t(idr[0]) << 21) | (uint32_t(idr[1] & 0xE0) << 13) | (uint32_t(idr[1] & 0x07) << 15) |
                   (uint32_t(idr[2]) << 7) | (uint32_t(idr[3]) >> 1);
        frame.isRTR = (idr[3] & 1) != 0;
    } else {
        frame.id = (uint32_t(idr[0]) << 3) | (uint32_t(idr[1]) >> 5);
        frame.isRTR = (idr[1] & 0x10) != 0;
    }
}

constexpr common::CanFrame frame_in(std::span<const uint8_t, kBufferBytes> buffer) {
    common::CanFrame frame;
    decode_id(buffer.first<4>(), frame);
    frame.len = std::min<uint8_t>(buffer[kDlr] & 0x0F, 8);
    for (size_t k = 0; k < 8; k++) {
        frame.data[k] = buffer[kData + k];
    }
    return frame;
}

// A received frame into the receive buffer.
constexpr void put_frame(std::span<uint8_t, kBufferBytes> buffer, const common::CanFrame& frame) {
    std::ranges::copy(encode_id(frame), buffer.begin());
    for (size_t k = 0; k < 8; k++) {
        buffer[kData + k] = frame.data[k];
    }
    buffer[kDlr] = std::min<uint8_t>(frame.len, 8);
}

// IDAM: how the acceptance and mask registers are divided into filters.
enum class FilterMode : uint8_t { Bits32, Bits16, Bits8, Closed };

// The lowest filter that takes the frame. A set mask bit is one that does not matter; a standard frame has only IDR0
// and IDR1 to compare.
constexpr std::optional<uint8_t> filter_hit(const common::CanFrame& frame, FilterMode mode, std::span<const uint8_t> accept,
                                            std::span<const uint8_t> mask) {
    size_t width = 0;
    switch (mode) {
        case FilterMode::Bits32: width = 4; break;
        case FilterMode::Bits16: width = 2; break;
        case FilterMode::Bits8: width = 1; break;
        case FilterMode::Closed: return std::nullopt;
    }
    const IdBytes idr = encode_id(frame);
    const size_t compared = std::min<size_t>(width, frame.isExtended ? 4 : 2);
    for (size_t f = 0; (f + 1) * width <= accept.size(); f++) {
        bool match = true;
        for (size_t k = 0; k < compared; k++) {
            match = match && ((idr[k] ^ accept[f * width + k]) & ~mask[f * width + k]) == 0;
        }
        if (match) {
            return uint8_t(f);
        }
    }
    return std::nullopt;
}

// BTR0 and BTR1 with the clock CLKSRC selects.
constexpr uint32_t bit_rate(uint64_t clock_hz, uint8_t btr0, uint8_t btr1) {
    const uint32_t prescaler = (btr0 & 0x3Fu) + 1;
    const uint32_t tseg1 = (btr1 & 0x0Fu) + 1;
    const uint32_t tseg2 = ((uint32_t(btr1) >> 4) & 0x07u) + 1;
    return uint32_t(clock_hz / (uint64_t(prescaler) * (1 + tseg1 + tseg2)));
}

// SOF to the end of the intermission, without stuff bits.
constexpr uint64_t frame_bits(const common::CanFrame& frame) {
    return (frame.isExtended ? 67u : 47u) + 8ull * common::classic_payload_bytes(frame);
}

// Of the buffers in `queued` (a bit each) the one with the lowest local priority value, ties to the lowest buffer; -1
// if none is.
constexpr int next_to_send(uint8_t queued, const std::array<uint8_t, kTransmitBuffers>& priority) {
    int best = -1;
    for (int b = 0; b < kTransmitBuffers; b++) {
        if ((queued & (1 << b)) != 0 && (best < 0 || priority[size_t(b)] < priority[size_t(best)])) {
            best = b;
        }
    }
    return best;
}

}  // namespace sim::mscan
