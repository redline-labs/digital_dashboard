// SPDX-License-Identifier: GPL-3.0-or-later
//
// Around a compressed stream:
//
//     FF FF, LE16 length of everything
//     "MoTeC" 01 0A, codec, BE16 CRC of these 8 bytes
//     01, length of this section, length of the properties,
//         the codec's properties, LE16 CRC of the section
//     the stream
//     "CeToM" 01 0F, BE16 checksum of the data, BE32 its size, BE16 CRC of these
#include "pdm_config/stored_config.h"

#include <algorithm>
#include <utility>

#include "codecs.h"
#include "crc/crc.h"
#include "pdm_config/decimal.h"
#include "pdm_config/image.h"

namespace pdm_config
{

namespace
{

using Bytes = std::vector<uint8_t>;
using Crc = crc::Accumulator<crc::kCrc16CcittFalse>;

constexpr std::array<uint8_t, 7> kMagic { 'M', 'o', 'T', 'e', 'C', 1, 0x0A };
constexpr std::array<uint8_t, 7> kTrailer { 'C', 'e', 'T', 'o', 'M', 1, 0x0F };
constexpr size_t kHeaderBytes = kMagic.size() + 1 + 2;
constexpr size_t kTrailerBytes = kTrailer.size() + 2 + 4 + 2;
constexpr uint16_t kType = 3;
// More than PDM Manager could ever have put in 23 KiB of flash, and what stops a
// damaged size from becoming an allocation.
constexpr size_t kLargest = size_t { 16 } << 20;

[[noreturn]] void damaged()
{
    throw ConfigError("the stored configuration is damaged");
}

void append(Bytes& out, std::span<const uint8_t> bytes)
{
    out.insert(out.end(), bytes.begin(), bytes.end());
}
void append_le(Bytes& out, uint32_t value, int bytes)
{
    for (int i = 0; i < bytes; ++i)
    {
        out.push_back(static_cast<uint8_t>(value >> (8 * i)));
    }
}
void append_be(Bytes& out, uint32_t value, int bytes)
{
    for (int i = bytes; i-- > 0;)
    {
        out.push_back(static_cast<uint8_t>(value >> (8 * i)));
    }
}
uint32_t be(std::span<const uint8_t> bytes)
{
    uint32_t value = 0;
    for (const uint8_t b : bytes)
    {
        value = (value << 8) | b;
    }
    return value;
}

uint16_t crc16(std::span<const uint8_t> bytes)
{
    return crc::compute<crc::kCrc16CcittFalse>(bytes);
}

// The checksum of the uncompressed data, with a bug that readers rely on:
// MoTeC.Compression.dll passes the length of each piece as 16 bits, so only the
// start of a piece counts. bzip2 gets pieces of 128 KiB, the others everything
// at once.
uint16_t checksum(Codec codec, std::span<const uint8_t> raw)
{
    const size_t piece = codec == Codec::Bzip2 ? 0x20000 : std::max<size_t>(raw.size(), 1);
    Crc sum;
    for (size_t at = 0; at < raw.size(); at += piece)
    {
        const size_t length = std::min(piece, raw.size() - at);
        sum.update(raw.subspan(at, length & 0xFFFF));
    }
    return sum.value();
}

struct Parts
{
    Codec codec;
    std::span<const uint8_t> properties;
    std::span<const uint8_t> body;
    uint16_t checksum;
    size_t size;
};

Parts take_apart(std::span<const uint8_t> block)
{
    const size_t length = stored_length(block);
    const size_t start = block.size() >= 2 && block[0] == 0xFF && block[1] == 0xFF ? 4 : 2;
    if (length < start + kHeaderBytes || length > block.size() ||
        !std::ranges::equal(block.subspan(start, kMagic.size()), kMagic))
    {
        throw ConfigError("there is no PDM Manager configuration here");
    }
    const std::span<const uint8_t> data = block.subspan(start, length - start);
    const std::span<const uint8_t> header = data.first(kHeaderBytes);
    if (crc16(header) != 0 || data.size() < kHeaderBytes + 5 + kTrailerBytes)
    {
        damaged();
    }
    const std::span<const uint8_t> trailer = data.last(kTrailerBytes);
    if (!std::ranges::equal(trailer.first(kTrailer.size()), kTrailer) || crc16(trailer) != 0)
    {
        damaged();
    }
    const std::span<const uint8_t> middle = data.subspan(kHeaderBytes, data.size() - kHeaderBytes - kTrailerBytes);
    const size_t section = middle[1];
    if (middle[0] != 1 || section < 3 || size_t { middle[2] } + 3 != section || section + 2 > middle.size() ||
        crc16(middle.first(section)) != (middle[section] | (middle[section + 1] << 8)))
    {
        damaged();
    }
    const uint8_t codec = header[kMagic.size()];
    if (codec >= kCodecs.size())
    {
        throw ConfigError("unknown compression " + decimal::integer(codec));
    }
    return { .codec = static_cast<Codec>(codec),
        .properties = middle.subspan(3, middle[2]),
        .body = middle.subspan(section + 2),
        .checksum = static_cast<uint16_t>(be(trailer.subspan(kTrailer.size(), 2))),
        .size = be(trailer.subspan(kTrailer.size() + 2, 4)) };
}

// A node of the channel map: a name, attributes and children, each counted.
void append_text(Bytes& out, std::string_view text)
{
    append_le(out, static_cast<uint32_t>(text.size()), 4);
    out.insert(out.end(), text.begin(), text.end());
}

Bytes smallest(std::span<const uint8_t> raw)
{
    Bytes best;
    for (const Codec codec : kCodecs)
    {
        Bytes block = pack_block(codec, raw);
        if (best.empty() || block.size() < best.size())
        {
            best = std::move(block);
        }
    }
    return best;
}

} // namespace

std::string_view to_string(Codec codec)
{
    switch (codec)
    {
    case Codec::Lzma:
        return "LZMA";
    case Codec::Ppmd:
        return "PPMd";
    case Codec::Bzip2:
        return "bzip2";
    }
    return "unknown";
}

std::vector<uint8_t> pack_block(Codec codec, std::span<const uint8_t> raw)
{
    const codecs::Stream stream = codecs::compress(codec, raw);
    Bytes header(kMagic.begin(), kMagic.end());
    header.push_back(std::to_underlying(codec));
    append_be(header, crc16(header), 2);

    Bytes section { 1, static_cast<uint8_t>(stream.properties.size() + 3),
        static_cast<uint8_t>(stream.properties.size()) };
    append(section, stream.properties);
    append_le(section, crc16(section), 2);

    Bytes trailer(kTrailer.begin(), kTrailer.end());
    append_be(trailer, checksum(codec, raw), 2);
    append_be(trailer, static_cast<uint32_t>(raw.size()), 4);
    append_be(trailer, crc16(trailer), 2);

    const size_t length = 4 + header.size() + section.size() + stream.body.size() + trailer.size();
    Bytes out { 0xFF, 0xFF };
    // Too long for the field is too long for the PDM: store() drops it.
    append_le(out, static_cast<uint32_t>(length), 2);
    append(out, header);
    append(out, section);
    append(out, stream.body);
    append(out, trailer);
    return out;
}

Codec block_codec(std::span<const uint8_t> block)
{
    return take_apart(block).codec;
}

std::vector<uint8_t> unpack_block(std::span<const uint8_t> block)
{
    const Parts parts = take_apart(block);
    if (parts.size > kLargest)
    {
        damaged();
    }
    Bytes raw = codecs::decompress(parts.codec, parts.properties, parts.body, parts.size);
    if (checksum(parts.codec, raw) != parts.checksum)
    {
        damaged();
    }
    return raw;
}

std::vector<uint8_t> channel_map(std::span<const NamedChannel> channels)
{
    Bytes out;
    append_text(out, "ChannelMap");
    append_le(out, 0, 4);
    append_le(out, static_cast<uint32_t>(channels.size()), 4);
    for (const NamedChannel& c : channels)
    {
        const std::array<std::pair<std::string_view, std::string>, 8> attributes { {
            { "DecimalPlaces", decimal::integer(static_cast<uint64_t>(c.decimals)) },
            { "Index", decimal::integer(c.index) },
            { "Mask", decimal::integer(c.mask) },
            { "Name", c.name },
            { "Signed", c.is_signed ? "1" : "0" },
            { "StepSize", decimal::general(c.step) },
            { "Units", c.units },
            { "Visible", "1" },
        } };
        append_text(out, "ChannelMapEntry");
        append_le(out, static_cast<uint32_t>(attributes.size()), 4);
        for (const auto& [key, value] : attributes)
        {
            append_text(out, key);
            append_text(out, value);
        }
        append_le(out, 0, 4);
    }
    return out;
}

Stored store(const Compiled& compiled, std::string_view pdm_file, size_t room)
{
    const Bytes map = channel_map(compiled.channels);
    if (map.size() > 0xFFFF)
    {
        return {};
    }
    Bytes raw;
    append_le(raw, kType, 2);
    append_le(raw, static_cast<uint32_t>(map.size()), 2);
    append(raw, map);
    const size_t without = raw.size();
    raw.insert(raw.end(), pdm_file.begin(), pdm_file.end());

    Bytes block = smallest(raw);
    if (block.size() <= room)
    {
        return { .block = std::move(block), .complete = true };
    }
    raw.resize(without);
    block = smallest(raw);
    if (block.size() <= room)
    {
        return { .block = std::move(block), .complete = false };
    }
    return {};
}

std::string stored_pdm_file(std::span<const uint8_t> block)
{
    const Bytes raw = unpack_block(block);
    if (raw.size() < 4 || raw[0] != kType || raw[1] != 0)
    {
        throw ConfigError("the stored configuration is of an unknown type");
    }
    const size_t start = 4 + (raw[2] | (size_t { raw[3] } << 8));
    if (start > raw.size())
    {
        damaged();
    }
    std::string file(raw.begin() + static_cast<std::ptrdiff_t>(start), raw.end());
    file.erase(file.find_last_not_of('\0') + 1); // PDM Manager ends it with a NUL
    return file;
}

} // namespace pdm_config
