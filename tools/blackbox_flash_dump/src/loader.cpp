#include "blackbox_flash_dump/loader.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>

#include "blackbox_flash_dump/payload.h"

namespace blackbox_flash_dump {

namespace {

// Something on the line went wrong, and asking again may help.
class LineError : public DumpError {
   public:
    using DumpError::DumpError;
};

constexpr uint8_t kSync = 0x00;
constexpr uint8_t kAnswer = 0xD5;
// D5 misread, which an erratum of the related XC2300 Alpha reports for single-wire links.
constexpr uint8_t kAnswerMisread = 0xF5;

uint16_t word_at(std::span<const uint8_t> bytes, size_t at) {
    return static_cast<uint16_t>(bytes[at] | bytes[at + 1] << 8);
}

}  // namespace

Loader::Loader(byte_stream::ByteStream& line, unsigned baud, Options options)
    : line_(line), baud_(baud), options_(options) {
}

std::vector<uint8_t> Loader::receive(size_t count, const char* what) {
    // Ten bits a byte, and a fifth more for an adapter that hands them over in lumps.
    const auto line_time = std::chrono::milliseconds(12'000 * count / baud_);
    std::vector<uint8_t> out = collect(line_, count, options_.reply + line_time);
    if (out.size() != count) {
        throw LineError(fmt::format("timeout: {}: {} of {} bytes: {}", what, out.size(), count,
                                    hex(std::span(out).first(std::min<size_t>(out.size(), 16)))));
    }
    return out;
}

void Loader::transmit(std::span<const uint8_t> bytes) {
    send(line_, bytes);
    if (echo_ && !std::ranges::equal(receive(bytes.size(), "our own echo"), bytes)) {
        throw LineError("what came back is not what was sent: both ends may be driving the line");
    }
}

void Loader::probe() {
    discard(line_, std::chrono::milliseconds{0}, options_.reply);
    send(line_, std::array{kSync});
    // More than the two bytes there can be, to see it when something else is talking.
    const std::vector<uint8_t> received = collect(line_, 8, options_.reply);
    echo_ = !received.empty() && received.front() == kSync;
    const auto answer = std::span(received).subspan(echo_ ? 1 : 0);
    if (answer.empty()) {
        throw DumpError(echo_ ? "only our own echo came back: the wire works, but the chip is not in the bootloader"
                              : "no answer from the bootloader, and no echo: wrong port or switch position, or no power");
    }
    if (answer.size() != 1 || (answer[0] != kAnswer && answer[0] != kAnswerMisread)) {
        throw DumpError("not the bootloader's answer: " + hex(received) +
                        " (the firmware talking, or the wrong baud rate)");
    }
}

void Loader::start() {
    transmit(kStage1);
    transmit(kStage2);
    if (receive(1, "the read server's ready byte").front() != kReady) {
        throw DumpError("the read server did not start");
    }
}

std::vector<uint8_t> Loader::request(uint32_t address, uint32_t bytes) {
    const auto segment = static_cast<uint8_t>(address >> 16);
    const auto offset = static_cast<uint16_t>(address & 0xFFFF);
    const auto words = static_cast<uint16_t>(bytes / 2);
    transmit(std::array{kReadCommand, segment, static_cast<uint8_t>(offset & 0xFF), static_cast<uint8_t>(offset >> 8),
                        static_cast<uint8_t>(words & 0xFF), static_cast<uint8_t>(words >> 8)});
    std::vector<uint8_t> reply = receive(bytes + 2, "the data");
    unsigned sum = 0u + segment + offset + words;
    for (size_t k = 0; k < bytes; k += 2) {
        sum += word_at(reply, k);
    }
    if ((sum & 0xFFFF) != word_at(reply, bytes)) {
        throw LineError("bad checksum");
    }
    reply.resize(bytes);
    return reply;
}

std::vector<uint8_t> Loader::read(uint32_t address, uint32_t bytes) {
    // Zero words would be 65536 to the server, and an odd address a trap it does not come back from.
    if (address % 2 != 0 || bytes % 2 != 0 || bytes == 0 || address > 0xFF'FFFF || (address & 0xFFFF) + bytes > 0x1'0000) {
        throw DumpError(fmt::format("{} bytes at {:06X} is not an even range within one segment", bytes, address));
    }
    for (unsigned attempt = 0;; attempt++) {
        try {
            return request(address, bytes);
        } catch (const LineError& e) {
            if (attempt == options_.retries) {
                throw DumpError(fmt::format("reading {:06X}: {}", address, e.what()));
            }
            SPDLOG_WARN("reading {:06X}: {}; trying again", address, e.what());
            ++retried_;
            // The rest of a reply that was given up on must not be taken for the start of the next.
            discard(line_, options_.quiet, 10 * options_.reply);
        }
    }
}

uint16_t Loader::read_word(uint32_t address) {
    return word_at(read(address, 2), 0);
}

void Loader::read_range(uint32_t address, uint32_t bytes, std::vector<uint8_t>& out) {
    while (bytes != 0) {
        const uint32_t n = std::min({kChunk, bytes, 0x1'0000 - (address & 0xFFFF)});
        const std::vector<uint8_t> part = read(address, n);
        out.insert(out.end(), part.begin(), part.end());
        address += n;
        bytes -= n;
    }
}

Identity Loader::identify() {
    Identity id;
    id.manufacturer = read_word(0x00'F07E);
    id.chip = read_word(0x00'F07C);
    id.memory = read_word(0x00'F07A);
    id.programming = read_word(0x00'F078);
    id.flash_control = read_word(0xFF'FF02);
    id.flash_status = read_word(0xFF'FF0A);
    return id;
}

}  // namespace blackbox_flash_dump
