// Reading an XC2331D's memory through its ROM UART bootloader.
//
// The ROM measures the baud rate from a 00, answers D5, takes 32 bytes and runs them. Those take a read server
// (payload.h), which answers until the chip is reset. It goes on one wire: the pin that receives also sends, and where
// the adapter shows us that wire our own bytes come back first and are checked.
//
// A reply's sum covers the address and length asked for, so a reply to anything else is not taken for the answer.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "blackbox_flash_dump/line.h"

namespace blackbox_flash_dump {

inline constexpr uint32_t kChunk = 256;  // bytes in one request
inline constexpr unsigned kDefaultBaud = 9600;
// What the ROM can measure.
inline constexpr unsigned kMinBaud = 2400;
inline constexpr unsigned kMaxBaud = 19200;

struct Identity {
    uint16_t manufacturer = 0;
    uint16_t chip = 0;
    uint16_t memory = 0;
    uint16_t programming = 0;
    uint16_t flash_control = 0;  // IMBCTRH
    uint16_t flash_status = 0;   // FSR_PROT

    // While it is on, flash reads as filler.
    bool read_protected() const {
        return (flash_control >> 2 & 3) != 2;
    }
    bool is_xc2331d() const {
        return manufacturer == 0x1820 && chip == 0x2801 && memory == 0x3028 && programming == 0x1313;
    }
};

// FSR_PROT's bits for a double-bit ECC error and a protection error.
inline constexpr uint16_t kFlashErrors = 0x0810;

class Loader {
   public:
    struct Options {
        std::chrono::milliseconds reply{1000};  // for the first byte; what the bytes themselves take is added
        std::chrono::milliseconds quiet{300};   // the line is silent this long before a retry
        unsigned retries = 2;
    };
    // `baud` is what the port is set to.
    Loader(byte_stream::ByteStream& line, unsigned baud, Options options);
    Loader(byte_stream::ByteStream& line, unsigned baud) : Loader(line, baud, Options{}) {
    }

    // Sends the 00. Works once after a reset. Throws unless the ROM answers.
    void probe();
    // Loads the read server. After probe(), once.
    void start();

    // One request: `bytes` even and at most a segment, all in one segment, from an even address.
    std::vector<uint8_t> read(uint32_t address, uint32_t bytes);
    uint16_t read_word(uint32_t address);
    // Any even range, appended to `out`: after a throw it holds what was read until then.
    void read_range(uint32_t address, uint32_t bytes, std::vector<uint8_t>& out);

    Identity identify();

    bool echo() const {
        return echo_;
    }
    unsigned retried() const {
        return retried_;
    }

   private:
    void transmit(std::span<const uint8_t> bytes);
    std::vector<uint8_t> receive(size_t count, const char* what);
    std::vector<uint8_t> request(uint32_t address, uint32_t bytes);

    byte_stream::ByteStream& line_;
    unsigned baud_;
    Options options_;
    bool echo_ = false;
    unsigned retried_ = 0;
};

}  // namespace blackbox_flash_dump
