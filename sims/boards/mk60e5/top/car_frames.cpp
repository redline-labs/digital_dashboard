#include "mk60e5/top/car_frames.h"

namespace sim::mk60e5 {

namespace {

uint8_t with_nibble(uint8_t byte, Nibble nibble, uint8_t value) {
    switch (nibble) {
        case Nibble::Low: return uint8_t((byte & 0xF0) | (value & 0x0F));
        case Nibble::High: return uint8_t((byte & 0x0F) | ((value & 0x0F) << 4));
    }
    return byte;
}

}  // namespace

uint8_t sum8(uint16_t id, std::span<const uint8_t> bytes) {
    uint32_t sum = id;
    for (const uint8_t byte : bytes) {
        sum += byte;
    }
    return uint8_t(sum + (sum >> 8));
}

uint8_t sum4(uint16_t id, std::span<const uint8_t> bytes) {
    const uint8_t sum = sum8(id, bytes);
    return uint8_t((sum + (sum >> 4)) & 0x0F);
}

uint8_t crc_j1850(std::span<const uint8_t> bytes) {
    constexpr uint8_t kPolynomial = 0x1D;
    uint8_t crc = 0xFF;
    for (const uint8_t byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80) != 0 ? uint8_t((crc << 1) ^ kPolynomial) : uint8_t(crc << 1);
        }
    }
    return crc ^ 0xFF;
}

Payload stamped(const CarFrame& frame, Payload data, uint8_t count) {
    if (frame.counts()) {
        uint8_t& byte = data[frame.alive.byte];
        byte = with_nibble(byte, frame.alive.nibble, count);
    }
    const std::span<const uint8_t> bytes(data.data(), frame.length);
    uint8_t& place = data[frame.checksum.byte];
    switch (frame.checksum.kind) {
        case ChecksumKind::None: break;
        case ChecksumKind::Sum8:
            place = 0;
            place = sum8(frame.id, bytes);
            break;
        case ChecksumKind::Sum4:
            place = with_nibble(place, frame.checksum.nibble, 0);
            place = with_nibble(place, frame.checksum.nibble, sum4(frame.id, bytes));
            break;
        case ChecksumKind::CrcJ1850: place = crc_j1850(bytes.first(frame.checksum.byte)); break;
    }
    return data;
}

}  // namespace sim::mk60e5
