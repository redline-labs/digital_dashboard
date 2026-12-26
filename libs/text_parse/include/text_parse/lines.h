// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <optional>
#include <string_view>

namespace text_parse
{

struct Line
{
    // Verbatim, without its terminator: a view into the text being read.
    std::string_view text;
    // 1-based.
    int number { 0 };
};

// Walks text a line at a time. Lines end in LF or CRLF, and the last one need
// not end at all. Bytes are not interpreted, so Latin-1 and UTF-8 both pass.
class LineReader
{
public:
    constexpr explicit LineReader(std::string_view text)
        : rest_(text)
    {
    }

    constexpr std::optional<Line> next()
    {
        if (rest_.empty())
        {
            return std::nullopt;
        }

        const size_t newline = rest_.find('\n');
        std::string_view text = rest_.substr(0, newline);
        rest_.remove_prefix(newline == std::string_view::npos ? rest_.size() : newline + 1);
        if (text.ends_with('\r'))
        {
            text.remove_suffix(1);
        }
        return Line { text, ++number_ };
    }

private:
    std::string_view rest_;
    int number_ { 0 };
};

} // namespace text_parse
