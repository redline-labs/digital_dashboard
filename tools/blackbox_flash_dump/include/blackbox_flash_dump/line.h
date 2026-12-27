// What both conversations on the box's serial line are made of.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "byte_stream/byte_stream.h"

namespace blackbox_flash_dump {

class DumpError : public std::runtime_error {
   public:
    using std::runtime_error::runtime_error;
};

// Up to `count` bytes: fewer if no more came within `timeout` of the call. Throws if the port is gone.
std::vector<uint8_t> collect(byte_stream::ByteStream& line, size_t count, std::chrono::milliseconds timeout);

// Reads and drops what comes until nothing has for `quiet`, for at most `limit`.
void discard(byte_stream::ByteStream& line, std::chrono::milliseconds quiet, std::chrono::milliseconds limit);

void send(byte_stream::ByteStream& line, std::span<const uint8_t> bytes);

// "50 01 05", or "(nothing)".
std::string hex(std::span<const uint8_t> bytes);

}  // namespace blackbox_flash_dump
