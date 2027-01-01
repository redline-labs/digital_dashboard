// SPDX-License-Identifier: GPL-3.0-or-later
//
// The output current calibration (layout::kCurrentCal): per output, how the
// firmware turns a raw current-sense count into the one it reports (0.5 A/bit for
// outputs 1-8, 0.2 A/bit for 9-32). The factory's, different in every unit, and
// not recoverable once erased.
#ifndef PDM_CONFIG_CURRENT_CAL_H
#define PDM_CONFIG_CURRENT_CAL_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "crc/crc.h"
#include "pdm_config/error.h"
#include "pdm_config/layout.h"

namespace pdm_config
{

struct OutputCurrentCal
{
    std::array<uint8_t, 32> low_lut {}; // raw < 32: the calibrated count is low_lut[raw]
    uint16_t gain = 128;                // raw >= 32: t = raw * gain + offset (16 bits);
    int16_t offset = 0;                 //            0xFF if t bit 15 is set, else t >> 7

    // the firmware's calibration of one raw count
    constexpr uint8_t apply(uint8_t raw) const
    {
        if (raw < 32)
        {
            return low_lut[raw];
        }
        const uint16_t t = static_cast<uint16_t>(raw * gain + offset);
        return (t & 0x8000) != 0 ? 0xFF : static_cast<uint8_t>(t >> 7);
    }

    constexpr bool operator==(const OutputCurrentCal&) const = default;
};

struct CurrentCal
{
    std::array<OutputCurrentCal, layout::kOutputs> outputs {};

    constexpr bool operator==(const CurrentCal&) const = default;
};

// raw count = calibrated count on every output
constexpr CurrentCal unity_current_cal()
{
    CurrentCal cal;
    for (OutputCurrentCal& o : cal.outputs)
    {
        for (size_t i = 0; i < o.low_lut.size(); ++i)
        {
            o.low_lut[i] = static_cast<uint8_t>(i);
        }
    }
    return cal;
}

inline constexpr size_t kCalEntryBytes = 36;
// A 4-byte header, the outputs, the CRC.
inline constexpr size_t kCurrentCalBytes = 4 + layout::kOutputs * kCalEntryBytes + 2;

// The block, to be placed at layout::kCurrentCal.
constexpr std::array<uint8_t, kCurrentCalBytes> encode_current_cal(const CurrentCal& cal)
{
    std::array<uint8_t, kCurrentCalBytes> block {};
    const auto put16 = [&](size_t at, unsigned value) {
        block[at] = static_cast<uint8_t>(value >> 8);
        block[at + 1] = static_cast<uint8_t>(value);
    };
    put16(0, 1); // format
    put16(2, kCurrentCalBytes);
    for (size_t k = 0; k < cal.outputs.size(); ++k)
    {
        const size_t at = 4 + k * kCalEntryBytes;
        std::ranges::copy(cal.outputs[k].low_lut, block.data() + at);
        put16(at + 32, cal.outputs[k].gain);
        put16(at + 34, static_cast<uint16_t>(cal.outputs[k].offset));
    }
    put16(kCurrentCalBytes - 2, crc::compute<crc::kCrc16CcittFalse>(std::span<const uint8_t>(block).first(kCurrentCalBytes - 2)));
    return block;
}

// Throws ConfigError on a bad header, length or CRC.
constexpr CurrentCal decode_current_cal(std::span<const uint8_t> block)
{
    const auto get16 = [&](size_t at) { return static_cast<uint16_t>((block[at] << 8) | block[at + 1]); };
    if (block.size() < kCurrentCalBytes || get16(0) != 1 || get16(2) != kCurrentCalBytes)
    {
        throw ConfigError("current calibration: not a format-1 block of a PDM's length");
    }
    if (get16(kCurrentCalBytes - 2) != crc::compute<crc::kCrc16CcittFalse>(block.first(kCurrentCalBytes - 2)))
    {
        throw ConfigError("current calibration: CRC mismatch");
    }
    CurrentCal cal;
    for (size_t k = 0; k < cal.outputs.size(); ++k)
    {
        const size_t at = 4 + k * kCalEntryBytes;
        std::ranges::copy(block.subspan(at, 32), cal.outputs[k].low_lut.begin());
        cal.outputs[k].gain = get16(at + 32);
        cal.outputs[k].offset = static_cast<int16_t>(get16(at + 34));
    }
    return cal;
}

static_assert(decode_current_cal(encode_current_cal(unity_current_cal())) == unity_current_cal());

} // namespace pdm_config

#endif // PDM_CONFIG_CURRENT_CAL_H
