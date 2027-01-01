// SPDX-License-Identifier: GPL-3.0-or-later
//
// The copy of the configuration that PDM Manager keeps in the unit, behind the
// image. Its "Get Configuration" and its monitor need it; the firmware ignores
// it. Uncompressed it is
//
//     LE16 type (3), LE16 map length, channel map, the .pdm file
//
// where the map tells the monitor where each channel is. PDM Manager compresses
// it with LZMA, bzip2 and PPMd and keeps the smallest, and so does this.
#ifndef PDM_CONFIG_STORED_CONFIG_H
#define PDM_CONFIG_STORED_CONFIG_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pdm_config/compiler.h"

namespace pdm_config
{

// The values are the format's.
enum class Codec : uint8_t
{
    Lzma = 0,
    Ppmd = 1,
    Bzip2 = 2,
};
inline constexpr std::array<Codec, 3> kCodecs { Codec::Lzma, Codec::Ppmd, Codec::Bzip2 };

std::string_view to_string(Codec codec);

// One compressed block with its header and checksums, and back. unpack() throws
// ConfigError on anything damaged; what follows the block is ignored.
std::vector<uint8_t> pack_block(Codec codec, std::span<const uint8_t> raw);
std::vector<uint8_t> unpack_block(std::span<const uint8_t> block);
// What a block says it was compressed with.
Codec block_codec(std::span<const uint8_t> block);

std::vector<uint8_t> channel_map(std::span<const NamedChannel> channels);

struct Stored
{
    std::vector<uint8_t> block;  // empty if not even the channel map fits
    bool complete = false;       // the configuration itself is in it
};

// At most `room` bytes: without the configuration if that does not fit, as PDM
// Manager does it. The PDM works either way, but nothing can read it back.
Stored store(const Compiled& compiled, std::string_view pdm_file, size_t room);

// The .pdm file, or an empty string if the block has only the map.
std::string stored_pdm_file(std::span<const uint8_t> block);

} // namespace pdm_config

#endif // PDM_CONFIG_STORED_CONFIG_H
