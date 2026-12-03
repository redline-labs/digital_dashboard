// The Zynq-7000 boot header, as the BootROM reads it from Quad-SPI flash (UG585 v1.7, section 6.3.2), and the
// decisions it takes from it: which header is valid (6.3.9, the search in 32 KB steps), which register
// initialization pairs it may apply (table 6-7), and what it copies to OCM and where it jumps.
//
// Pure functions over the flash's bytes, constexpr, so the decisions are tested at compile time. The work itself --
// the writes, the copy, the cores' state on exit -- is BootRom (zynq7000/soc.h). Secure (encrypted) boot is not
// modelled: such a header is refused rather than half booted.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "zynq7000/map.h"

namespace sim::zynq7000::boot {

inline constexpr uint32_t kWidthDetection = 0xAA995566;
inline constexpr uint32_t kImageIdentification = 0x584C4E58;  // "XLNX"
inline constexpr uint32_t kEncryptedEfuse = 0xA5C3C5A3, kEncryptedBbram = 0x3A5C3C5A;
inline constexpr uint32_t kSearchStep = 0x8000;
inline constexpr uint32_t kSearchLimit = 0x02000000;  // 32 MB (16 MB when the second device is stacked: not modelled)
inline constexpr uint32_t kHeaderSize = 0x8C0;        // the image may not start before this
inline constexpr uint32_t kMaxOcmImage = 0x30000;     // 192 KB: the OCM the ROM leaves at 0
inline constexpr uint32_t kXipLimit = 0x01000000;     // XIP code must be in the first 16 MB of linear Quad-SPI
inline constexpr unsigned kRegisterPairs = 256;

// Why a boot stops in the ROM. The value is UG585 table 6-18's error code where it gives one for the case, and
// otherwise a number of ours above 0xF000.
enum class Error : uint16_t {
    None = 0,
    NoHeader = 0x200C,            // no valid header within the search range
    StartOutsideOcm = 0x2108,     // Start of Execution at or above 192 KB
    ImageTooLong = 0x210D,        // more than 192 KB to copy
    RestrictedRegister = 0x2111,  // a register initialization pair outside table 6-7
    Encrypted = 0xF001,           // secure boot: not modelled
    SourceOutsideFlash = 0xF002,  // the image is not all in the flash
    BadSourceOffset = 0xF003,     // below 0x8C0 or not 64-byte aligned
    XipOutsideFlash = 0xF004,     // execute-in-place start not in the first 16 MB of linear Quad-SPI
};

constexpr std::string_view describe(Error e) {
    switch (e) {
        case Error::None:
            return "none";
        case Error::NoHeader:
            return "no valid boot header in the search range";
        case Error::StartOutsideOcm:
            return "start of execution is past 192 KB";
        case Error::ImageTooLong:
            return "image longer than 192 KB";
        case Error::RestrictedRegister:
            return "register initialization outside the allowed ranges";
        case Error::Encrypted:
            return "encrypted image (secure boot is not modelled)";
        case Error::SourceOutsideFlash:
            return "image extends past the end of flash";
        case Error::BadSourceOffset:
            return "source offset below 0x8C0 or not 64-byte aligned";
        case Error::XipOutsideFlash:
            return "execute-in-place start outside the first 16 MB of linear Quad-SPI";
    }
    return "unknown";
}

struct RegisterWrite {
    uint32_t address;
    uint32_t value;
};

struct Plan {
    Error error = Error::None;
    uint32_t header = 0;         // flash offset of the header used
    bool execute_in_place = false;
    uint32_t source = 0;         // flash offset of the image (header + Source Offset)
    uint32_t length = 0;         // bytes to copy to OCM 0
    uint32_t start = 0;          // where CPU 0 starts
    std::array<RegisterWrite, kRegisterPairs> writes{};
    unsigned write_count = 0;
};

constexpr uint32_t word(std::span<const uint8_t> flash, size_t at) {
    if (at + 4 > flash.size()) return 0;
    return uint32_t(flash[at]) | uint32_t(flash[at + 1]) << 8 | uint32_t(flash[at + 2]) << 16 |
           uint32_t(flash[at + 3]) << 24;
}

// The header checksum: the words from 0x020 to 0x044, summed, inverted.
constexpr uint32_t checksum(std::span<const uint8_t> flash, size_t header) {
    uint32_t sum = 0;
    for (size_t at = 0x20; at <= 0x44; at += 4) sum += word(flash, header + at);
    return ~sum;
}

// A header the ROM accepts at `at`: the identification word and the checksum (6.3.9). The width-detection word is
// what a QSPI boot needs first of all; without it the ROM does not get as far as searching.
constexpr bool valid_header(std::span<const uint8_t> flash, size_t at) {
    return at + kHeaderSize <= flash.size() && word(flash, at + 0x24) == kImageIdentification &&
           word(flash, at + 0x48) == checksum(flash, at);
}

// Table 6-7, non-secure boot: the registers the initialization pairs may write.
constexpr bool register_allowed(uint32_t a) {
    if (a % 4 != 0) return false;
    const auto in = [a](uint32_t lo, uint32_t hi) { return a >= lo && a <= hi; };
    if (in(0xE0001000, 0xE0001FFC)) return true;  // UART 1
    if (in(0xE000D000, 0xE000DFFC)) return true;  // Quad-SPI
    if (in(0xE000E000, 0xE000EFFC)) return true;  // SMC
    if (in(0xE0100004, 0xE0100FFC)) return a != 0xE0100058;  // SDIO 0
    if (in(0xF8006000, 0xF8006FFC)) return true;  // DDR controller
    if (in(0xF8000100, 0xF8000234)) return a != 0xF80001B0 && a != 0xF8000200;  // SLCR clocks
    if (a == 0xF800024C) return true;
    if (in(0xF8000304, 0xF8000834)) return true;  // SLCR MIO and resets
    if (in(0xF8000A00, 0xF8000A8C)) return true;
    if (in(0xF8000AB0, 0xF8000B74)) return true;
    return false;
}

// What the ROM does with `flash` (as linear Quad-SPI presents it, from offset 0).
constexpr Plan plan(std::span<const uint8_t> flash) {
    Plan p;
    if (word(flash, 0x20) != kWidthDetection) {
        p.error = Error::NoHeader;
        return p;
    }
    size_t at = 0;
    while (at < kSearchLimit && !valid_header(flash, at)) at += kSearchStep;
    if (at >= kSearchLimit) {
        p.error = Error::NoHeader;
        return p;
    }
    p.header = uint32_t(at);
    const uint32_t encryption = word(flash, at + 0x28);
    if (encryption == kEncryptedEfuse || encryption == kEncryptedBbram) {
        p.error = Error::Encrypted;
        return p;
    }
    for (unsigned k = 0; k < kRegisterPairs; ++k) {
        const uint32_t address = word(flash, at + 0xA0 + 8 * k);
        if (address == 0xFFFFFFFF) break;
        if (!register_allowed(address)) {
            p.error = Error::RestrictedRegister;
            return p;
        }
        p.writes[p.write_count++] = {address, word(flash, at + 0xA4 + 8 * k)};
    }
    const uint32_t offset = word(flash, at + 0x30);
    p.length = word(flash, at + 0x34);
    p.start = word(flash, at + 0x3C);
    if (p.length == 0) {
        p.execute_in_place = true;
        if (p.start < map::kLinearQspi || p.start - map::kLinearQspi >= kXipLimit ||
            p.start - map::kLinearQspi >= flash.size()) {
            p.error = Error::XipOutsideFlash;
        }
        return p;
    }
    if (offset < kHeaderSize || offset % 64 != 0) {
        p.error = Error::BadSourceOffset;
        return p;
    }
    if (p.length > kMaxOcmImage) {
        p.error = Error::ImageTooLong;
        return p;
    }
    if (p.start >= kMaxOcmImage) {
        p.error = Error::StartOutsideOcm;
        return p;
    }
    p.source = uint32_t(at) + offset;
    if (p.source < at || uint64_t(p.source) + p.length > flash.size()) {
        p.error = Error::SourceOutsideFlash;
        return p;
    }
    return p;
}

}  // namespace sim::zynq7000::boot
