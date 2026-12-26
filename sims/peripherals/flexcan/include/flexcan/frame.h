// A CAN 2.0 frame as the controller holds it, and its length on the wire: bits, stuff bits and arbitration.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "common/can_bus.h"

namespace sim::peripherals::flexcan {

// Unlike the bus's frame it keeps the DLC as sent (0..15): the field decides the CRC and the stuffing, and a receiver
// stores it, though no frame carries more than eight bytes.
struct Frame {
    static constexpr uint8_t kMaxBytes = 8;
    static constexpr uint8_t kMaxDlc = 15;

    uint32_t id = 0;
    uint8_t dlc = 0;
    bool extended = false;
    bool remote = false;
    uint8_t unused = 0;
    std::array<uint8_t, kMaxBytes> data{};

    constexpr uint8_t data_bytes() const {
        return remote ? uint8_t{0} : std::min(dlc, kMaxBytes);
    }
    // the same message: id, format and kind agree
    constexpr bool same_message(const Frame& other) const {
        return id == other.id && extended == other.extended && remote == other.remote;
    }
    constexpr bool operator==(const Frame&) const = default;
};

// None for what no CAN 2.0 node can have sent: an FD frame, an error frame, an identifier wider than its format.
inline std::optional<Frame> from_bus(const common::CanFrame& frame) {
    if (frame.isFD || frame.isError || !frame.id_fits()) {
        return std::nullopt;
    }
    Frame f;
    f.id = frame.id;
    f.dlc = std::min(frame.len, Frame::kMaxBytes);
    f.extended = frame.isExtended;
    f.remote = frame.isRTR;
    std::copy_n(frame.data.begin(), f.data_bytes(), f.data.begin());
    return f;
}

inline common::CanFrame to_bus(const Frame& frame) {
    common::CanFrame f;
    f.id = frame.id;
    f.len = std::min(frame.dlc, Frame::kMaxBytes);
    f.isExtended = frame.extended;
    f.isRTR = frame.remote;
    std::copy_n(frame.data.begin(), frame.data_bytes(), f.data.begin());
    return f;
}

// CAN 2.0B framing: start of frame, the 11-bit (base) id, RTR, IDE, r0 (an extended frame: SRR, IDE, the 18-bit
// extension, RTR, r1, r0), the DLC, the data and the CRC, all of it stuffed; then the CRC delimiter, the ACK slot and
// its delimiter, 7 bits of end of frame and 3 of intermission.
inline constexpr unsigned kIdExtensionBits = 18;
inline constexpr unsigned kCrcBits = 15;
inline constexpr unsigned kStuffRun = 5;  // after five equal bits a complementary one follows
inline constexpr uint64_t kEndOfFrameBits = 7;
inline constexpr uint64_t kIntermissionBits = 3;

// Bit times from a frame's start, stuff bits included.
struct FrameBits {
    uint64_t to_crc_field = 0;      // where receive buffers are matched
    uint64_t to_ack_delimiter = 0;  // to its end: where a missing acknowledge is detected

    // A frame is valid for a receiver at the last but one bit of its end of frame, for its transmitter at the end of
    // it (CAN 2.0B, "message validation").
    constexpr uint64_t valid_for_receiver() const {
        return to_ack_delimiter + kEndOfFrameBits - 1;
    }
    constexpr uint64_t valid_for_transmitter() const {
        return to_ack_delimiter + kEndOfFrameBits;
    }
    // with the intermission: the bus is free
    constexpr uint64_t total() const {
        return to_ack_delimiter + kEndOfFrameBits + kIntermissionBits;
    }
};

namespace detail {

// Counts the stuff bits as the bits go by, and computes the CRC.
class BitStream {
   public:
    constexpr void put(uint32_t value, unsigned bits) {
        for (unsigned i = bits; i-- > 0;) {
            const bool bit = ((value >> i) & 1) != 0;
            const bool feedback = bit != (((crc_ >> (kCrcBits - 1)) & 1) != 0);
            crc_ = (crc_ << 1) & 0x7FFF;
            if (feedback) {
                crc_ ^= 0x4599;
            }
            run_ = bit == level_ ? run_ + 1 : 1;
            level_ = bit;
            ++count_;
            if (run_ == kStuffRun) {
                ++count_;
                level_ = !level_;  // the stuff bit starts the next run
                run_ = 1;
            }
        }
    }
    constexpr uint32_t crc() const {
        return crc_;
    }
    constexpr uint64_t count() const {
        return count_;
    }

   private:
    uint32_t crc_ = 0;
    uint64_t count_ = 0;
    unsigned run_ = 0;
    bool level_ = false;
};

}  // namespace detail

constexpr FrameBits frame_bits(const Frame& frame) {
    detail::BitStream stream;
    const uint32_t rtr = frame.remote ? 1 : 0;
    stream.put(0, 1);  // start of frame
    if (frame.extended) {
        stream.put(frame.id >> kIdExtensionBits, 11);
        stream.put(3, 2);  // SRR, IDE
        stream.put(frame.id, kIdExtensionBits);
        stream.put(rtr, 1);
        stream.put(0, 2);  // r1, r0
    } else {
        stream.put(frame.id, 11);
        stream.put(rtr, 1);
        stream.put(0, 2);  // IDE, r0
    }
    stream.put(frame.dlc, 4);
    for (size_t i = 0; i < frame.data_bytes(); ++i) {
        stream.put(frame.data[i], 8);
    }
    FrameBits bits;
    bits.to_crc_field = stream.count();
    stream.put(stream.crc(), kCrcBits);
    bits.to_ack_delimiter = stream.count() + 3;  // CRC delimiter, ACK slot, ACK delimiter
    return bits;
}

// The arbitration field as the bus compares it; the lower key wins. The base id, RTR (extended: SRR) and IDE, then the
// extension and its RTR: a data frame wins over a remote frame of its id, a standard over an extended one.
constexpr uint64_t arbitration_key(const Frame& frame) {
    constexpr unsigned kBase = kIdExtensionBits + 3;
    const uint64_t rtr = frame.remote ? 1 : 0;
    if (!frame.extended) {
        return (uint64_t(frame.id & 0x7FF) << kBase) | (rtr << (kBase - 1));
    }
    const uint64_t base = (frame.id >> kIdExtensionBits) & 0x7FF;
    const uint64_t extension = frame.id & ((1u << kIdExtensionBits) - 1);
    return (base << kBase) | (uint64_t{3} << (kBase - 2)) | (extension << 1) | rtr;
}

}  // namespace sim::peripherals::flexcan
