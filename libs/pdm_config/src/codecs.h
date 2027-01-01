// SPDX-License-Identifier: GPL-3.0-or-later
//
// The three compressed streams, without any container. decompress() gives
// exactly `size` bytes or throws ConfigError.
#ifndef PDM_CONFIG_CODECS_H
#define PDM_CONFIG_CODECS_H

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "pdm_config/stored_config.h"

namespace pdm_config::codecs
{

struct Stream
{
    std::vector<uint8_t> properties;
    std::vector<uint8_t> body;
};

Stream compress(Codec codec, std::span<const uint8_t> raw);
std::vector<uint8_t> decompress(
    Codec codec, std::span<const uint8_t> properties, std::span<const uint8_t> body, size_t size);

} // namespace pdm_config::codecs

#endif // PDM_CONFIG_CODECS_H
