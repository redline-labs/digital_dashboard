// SPDX-License-Identifier: GPL-3.0-or-later
//
// A configuration as it is in flash: the block the firmware runs, then the copy
// of the .pdm file that PDM Manager keeps behind it.
#ifndef PDM_CONFIG_IMAGE_H
#define PDM_CONFIG_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <span>

#include "crc/crc.h"
#include "pdm_config/error.h"
#include "pdm_config/layout.h"

namespace pdm_config
{

// The length a block's header claims, or 0 if it is not a configuration.
constexpr size_t image_length(std::span<const uint8_t> header)
{
    if (header.size() < 4 || header[0] != 0 || header[1] != layout::kConfigFormat)
    {
        return 0;
    }
    const size_t length = (size_t { header[2] } << 8) | header[3];
    constexpr size_t kShortest = layout::kCompiledLogic - layout::kConfig + 2;
    return length < kShortest || length > layout::kConfigLimit ? 0 : length;
}

// The same for the stored copy, which may be preceded by FF FF.
constexpr size_t stored_length(std::span<const uint8_t> header)
{
    if (header.size() < 4)
    {
        return 0;
    }
    const size_t at = header[0] == 0xFF && header[1] == 0xFF ? 2 : 0;
    const size_t length = header[at] | (size_t { header[at + 1] } << 8);
    return length <= 4 || length > layout::kConfigLimit ? 0 : length;
}

struct SplitImage
{
    std::span<const uint8_t> image;
    std::span<const uint8_t> stored; // may be empty
};

// Throws ConfigError if `data` does not start with an undamaged configuration.
constexpr SplitImage split_image(std::span<const uint8_t> data)
{
    const size_t length = image_length(data);
    // A CRC over data and its own big-endian CRC is 0.
    if (length == 0 || length > data.size() || crc::compute<crc::kCrc16CcittFalse>(data.first(length)) != 0)
    {
        throw ConfigError("not a PDM configuration image, or it is damaged");
    }
    return { data.first(length), data.subspan(length) };
}

} // namespace pdm_config

#endif // PDM_CONFIG_IMAGE_H
