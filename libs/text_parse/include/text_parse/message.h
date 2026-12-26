// SPDX-License-Identifier: GPL-3.0-or-later
//
// Building a diagnostic's text. fmt::format would read better but cannot run in
// a constant expression, and a parser that can only explain itself at run time
// has nothing to tell the compiler about a bad embedded file.
#pragma once

#include <charconv>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace text_parse
{

// Upper-case hexadecimal, zero-padded to `width`.
struct Hex
{
    uint64_t value { 0 };
    size_t width { 1 };
};

namespace detail
{

constexpr void append(std::string& out, std::string_view text)
{
    out += text;
}

constexpr void append(std::string& out, Hex hex)
{
    constexpr std::string_view digits = "0123456789ABCDEF";
    size_t width = 1;
    while (width < 16 && (hex.value >> (4 * width)) != 0)
    {
        ++width;
    }
    for (size_t i = width; i < hex.width; ++i)
    {
        out += '0';
    }
    while (width-- > 0)
    {
        out += digits[(hex.value >> (4 * width)) & 0xF];
    }
}

template <std::integral Number>
    requires(!std::same_as<Number, char> && !std::same_as<Number, bool>)
constexpr void append(std::string& out, Number number)
{
    char digits[24] {};
    // Through a type to_chars is certain to print as a number: uint8_t is a
    // character type to some of the standard library.
    std::to_chars_result result {};
    if constexpr (std::signed_integral<Number>)
    {
        result = std::to_chars(digits, digits + sizeof digits, static_cast<int64_t>(number));
    }
    else
    {
        result = std::to_chars(digits, digits + sizeof digits, static_cast<uint64_t>(number));
    }
    out.append(digits, static_cast<size_t>(result.ptr - digits));
}

} // namespace detail

// message("[", Hex { index, 4 }, "] maps ", bits, " bits")
template <typename... Parts>
constexpr std::string message(const Parts&... parts)
{
    std::string out;
    (detail::append(out, parts), ...);
    return out;
}

} // namespace text_parse
