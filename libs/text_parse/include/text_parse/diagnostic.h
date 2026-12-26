// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "text_parse/message.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace text_parse
{

enum class Severity
{
    // The file says something impossible or self-contradictory. Anything
    // derived from it is suspect.
    Error,
    // The file is readable but something in it is unusual enough to be worth
    // saying out loud.
    Warning,
};

struct Diagnostic
{
    Severity severity { Severity::Error };
    // 1-based, 0 when the diagnostic is about the file as a whole rather than a
    // particular place in it.
    int line { 0 };
    int column { 0 };
    std::string message;
};

// Formats as "12:5: error: ...", the shape editors already know how to jump to.
constexpr std::string to_string(const Diagnostic& diagnostic)
{
    const std::string_view severity
        = diagnostic.severity == Severity::Error ? "error" : "warning";
    if (diagnostic.line == 0)
    {
        return message(severity, ": ", diagnostic.message);
    }
    return message(diagnostic.line, ":", diagnostic.column, ": ", severity, ": ",
                   diagnostic.message);
}

constexpr bool has_errors(std::span<const Diagnostic> diagnostics)
{
    return std::ranges::any_of(
        diagnostics, [](const Diagnostic& d) { return d.severity == Severity::Error; });
}

// Text that outlives the constant evaluation that wrote it, which a std::string
// cannot, so that a static_assert can print it. Cut at the capacity.
struct StaticMessage
{
    std::array<char, 1024> text {};
    size_t length { 0 };

    constexpr void append(std::string_view more)
    {
        for (char c : more.substr(0, text.size() - length))
        {
            text[length++] = c;
        }
    }

    constexpr const char* data() const { return text.data(); }
    constexpr size_t size() const { return length; }
};

} // namespace text_parse
