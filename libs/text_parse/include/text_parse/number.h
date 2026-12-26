// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string_view>
#include <system_error>

namespace text_parse
{

// The whole of `digits` as an unsigned number. No sign, prefix or surrounding
// space: which of those a format allows is the format's business. A value past
// 64 bits is nullopt, not a wrapped number.
constexpr std::optional<uint64_t> parse_unsigned(std::string_view digits, int base = 10)
{
    uint64_t value = 0;
    const char* const end = digits.data() + digits.size();
    const auto [stopped, error] = std::from_chars(digits.data(), end, value, base);
    if (error != std::errc {} || stopped != end)
    {
        return std::nullopt;
    }
    return value;
}

} // namespace text_parse
