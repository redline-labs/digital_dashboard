// What was read off a unit, written to a directory:
//
//   image.s19        every byte read (gaps not read are absent)
//   manifest.json    the unit, the ranges read, the request types sent, the blocks' checks
//   config.bin       the configuration and what PDM Manager stored behind it: for `pdmtool flash`, and as
//                    sims/boards/pdm32 scenarios load it
//   config.pdm       the file that was stored, when it was
//   current_cal.bin  the current calibration
//   factory.bin      the factory block
//   bootloader.bin   the bootloader
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "pdm_protocol/read_session.h"

namespace pdmtool {

using pdm_protocol::Image;

// S1 records of up to 32 bytes over the contiguous runs, an S0 header and an S9.
std::string to_srec(const Image& image, const std::string& header);

// A [0]=0 [1]=format [2..3]=length ... CRC16 block (the configuration is format 9, the current calibration format 1):
// present, header_ok, length, crc_ok, and the bytes when the header is good.
struct BlockCheck {
    bool present = false;
    bool header_ok = false;
    uint32_t length = 0;
    bool crc_ok = false;
    std::vector<uint8_t> bytes;
};
BlockCheck check_block(const Image& image, uint32_t base, uint8_t format);

// Writes everything above into `out` and returns the manifest.
nlohmann::json write_dump(const pdm_protocol::ReadSession& session, const pdm_protocol::UnitInfo& unit,
                          const Image& image, std::span<const pdm_protocol::Range> ranges, double seconds,
                          const std::filesystem::path& out);

}  // namespace pdmtool
