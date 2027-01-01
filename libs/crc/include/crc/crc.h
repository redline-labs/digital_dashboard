// SPDX-License-Identifier: GPL-3.0-or-later
//
// Cyclic redundancy checks, each one a Profile: the five choices that tell one
// CRC from another of the same width, and the value it must give for the ASCII
// digits 1 to 9.
//
//     const uint16_t value = crc::compute<crc::kCrc16CcittFalse>(bytes);
//
// To add one, add its Profile below and its name to the list after them. It
// does not compile until it gives its published check value. Take the name and
// the values from the catalogue at reveng.sourceforge.io: "CRC-16 CCITT" alone
// means at least four different functions.
//
// Byte streams only. CAN's own CRCs run over single bits and are not here.
#pragma once

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <type_traits>

namespace crc
{

template <std::unsigned_integral Value>
    requires(sizeof(Value) >= 2)
struct Profile
{
    using value_type = Value;

    // Written the usual way, most significant bit first, whatever `reflected` is.
    Value poly {};
    Value init {};
    // Least significant bit first, for both the input bytes and the result.
    bool reflected {};
    Value xorOut {};
    // The CRC of "123456789".
    Value check {};
};

// CRC-16/IBM-3740, which most code calls CCITT-FALSE. MoTeC's PDM and its UTC
// gateway.
inline constexpr Profile<uint16_t> kCrc16CcittFalse {
    .poly = 0x1021, .init = 0xFFFF, .reflected = false, .xorOut = 0x0000, .check = 0x29B1
};

// CRC-32/ISO-HDLC: Ethernet, zlib, MCAP.
inline constexpr Profile<uint32_t> kCrc32 { .poly = 0x04C11DB7,
                                            .init = 0xFFFFFFFF,
                                            .reflected = true,
                                            .xorOut = 0xFFFFFFFF,
                                            .check = 0xCBF43926 };

namespace detail
{

template <std::unsigned_integral Value>
inline constexpr int kBits = std::numeric_limits<Value>::digits;

template <std::unsigned_integral Value>
constexpr Value reverse_bits(Value value)
{
    Value out = 0;
    for (int bit = 0; bit < kBits<Value>; ++bit)
    {
        out = static_cast<Value>((out << 1) | ((value >> bit) & 1));
    }
    return out;
}

// What one input byte does to an otherwise empty register.
template <const auto& P>
constexpr auto make_table()
{
    using Value = typename std::remove_cvref_t<decltype(P)>::value_type;
    std::array<Value, 256> table {};
    for (size_t byte = 0; byte < table.size(); ++byte)
    {
        Value r {};
        if constexpr (P.reflected)
        {
            r = static_cast<Value>(byte);
            for (int bit = 0; bit < 8; ++bit)
            {
                const Value shifted = static_cast<Value>(r >> 1);
                r = (r & 1) != 0 ? static_cast<Value>(shifted ^ reverse_bits(P.poly)) : shifted;
            }
        }
        else
        {
            r = static_cast<Value>(static_cast<Value>(byte) << (kBits<Value> - 8));
            for (int bit = 0; bit < 8; ++bit)
            {
                const Value shifted = static_cast<Value>(r << 1);
                r = (r >> (kBits<Value> - 1)) != 0 ? static_cast<Value>(shifted ^ P.poly) : shifted;
            }
        }
        table[byte] = r;
    }
    return table;
}

template <const auto& P>
inline constexpr auto kTable = make_table<P>();

} // namespace detail

// A CRC over data that comes in pieces. value() may be taken at any point and
// does not end it.
template <const auto& P>
class Accumulator
{
public:
    using Value = typename std::remove_cvref_t<decltype(P)>::value_type;

    constexpr Accumulator& update(std::span<const uint8_t> bytes)
    {
        for (const uint8_t byte : bytes)
        {
            if constexpr (P.reflected)
            {
                register_ = static_cast<Value>(detail::kTable<P>[(register_ ^ byte) & 0xFF]
                                               ^ (register_ >> 8));
            }
            else
            {
                const size_t index
                    = ((register_ >> (detail::kBits<Value> - 8)) ^ byte) & 0xFF;
                register_ = static_cast<Value>(detail::kTable<P>[index] ^ (register_ << 8));
            }
        }
        return *this;
    }

    constexpr Value value() const { return static_cast<Value>(register_ ^ P.xorOut); }

private:
    Value register_ { P.reflected ? detail::reverse_bits(P.init) : P.init };
};

template <const auto& P>
constexpr auto compute(std::span<const uint8_t> bytes)
{
    return Accumulator<P> {}.update(bytes).value();
}

namespace detail
{

inline constexpr std::array<uint8_t, 9> kDigits { '1', '2', '3', '4', '5', '6', '7', '8', '9' };

template <const auto&... P>
inline constexpr bool kGiveTheirCheckValues = ((compute<P>(kDigits) == P.check) && ...);

static_assert(kGiveTheirCheckValues<kCrc16CcittFalse, kCrc32>);

} // namespace detail

} // namespace crc
