// SPDX-License-Identifier: GPL-3.0-or-later
//
// The header already holds every profile to its published check value. Here: that
// the table agrees with the definition done a bit at a time, that pieces give
// what the whole does, and that the properties the users rely on hold.
#include "crc/crc.h"
#include "mctest/test.h"

#include <cstdint>
#include <span>
#include <vector>

namespace
{

// The definition, one bit at a time, from the profile alone.
template <const auto& P>
auto bit_by_bit(std::span<const uint8_t> bytes)
{
    using Value = typename std::remove_cvref_t<decltype(P)>::value_type;
    constexpr int kBits = std::numeric_limits<Value>::digits;
    Value r = P.init;
    for (const uint8_t byte : bytes)
    {
        for (int bit = 0; bit < 8; ++bit)
        {
            const bool in = ((byte >> (P.reflected ? bit : 7 - bit)) & 1) != 0;
            const bool top = ((r >> (kBits - 1)) & 1) != 0;
            r = static_cast<Value>(r << 1);
            if (in != top)
            {
                r = static_cast<Value>(r ^ P.poly);
            }
        }
    }
    return static_cast<Value>((P.reflected ? crc::detail::reverse_bits(r) : r) ^ P.xorOut);
}

std::vector<uint8_t> noise(size_t length)
{
    std::vector<uint8_t> out(length);
    uint32_t state = 0x12345678;
    for (uint8_t& byte : out)
    {
        state = state * 1664525 + 1013904223;
        byte = static_cast<uint8_t>(state >> 24);
    }
    return out;
}

template <const auto& P>
void check_profile()
{
    const auto bytes = noise(1000);
    const std::span<const uint8_t> all(bytes);
    for (const size_t length : { 0uz, 1uz, 2uz, 3uz, 255uz, 256uz, 1000uz })
    {
        CHECK_EQ(crc::compute<P>(all.first(length)), bit_by_bit<P>(all.first(length)));
    }
    for (const size_t cut : { 0uz, 1uz, 499uz, 1000uz })
    {
        crc::Accumulator<P> pieces;
        pieces.update(all.first(cut));
        CHECK_EQ(pieces.value(), crc::compute<P>(all.first(cut)));
        CHECK_EQ(pieces.update(all.subspan(cut)).value(), crc::compute<P>(all));
    }
}

} // namespace

TEST(crc16_ccitt_false)
{
    check_profile<crc::kCrc16CcittFalse>();
}

TEST(crc32)
{
    check_profile<crc::kCrc32>();
}

// A block that ends in its own CRC, high byte first, gives 0: how a PDM image
// is checked whole.
TEST(a_block_with_its_ccitt_false_crc_gives_zero)
{
    auto bytes = noise(64);
    const uint16_t value = crc::compute<crc::kCrc16CcittFalse>(bytes);
    bytes.push_back(static_cast<uint8_t>(value >> 8));
    bytes.push_back(static_cast<uint8_t>(value));
    CHECK_EQ(crc::compute<crc::kCrc16CcittFalse>(bytes), 0);
}
