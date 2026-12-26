// SPDX-License-Identifier: GPL-3.0-or-later
//
// Each check runs twice, once by the compiler and once by the program: the two
// evaluate different code paths in the standard library.
#include "text_parse/chars.h"
#include "text_parse/diagnostic.h"
#include "text_parse/flat_map.h"
#include "text_parse/lines.h"
#include "text_parse/message.h"
#include "text_parse/number.h"

#include "mctest/test.h"

using namespace text_parse;

#define BOTH(name)                                                                                 \
    static_assert(name());                                                                         \
    TEST(name##_at_run_time) { CHECK(name()); }

namespace
{

constexpr bool chars()
{
    return trim(" \t x y\v\f\r\n") == "x y" && trim("   ").empty() && trim("").empty()
        && iequals("SubNumber", "SUBNUMBER") && !iequals("a", "ab")
        // '@' and '`' are 0x20 apart, as letters are. Neither is one.
        && !iequals("@", "`") && !is_hex_digit('@') && !is_hex_digit('g') && is_hex_digit('F')
        && istarts_with("DUMMY0005", "Dummy") && !istarts_with("Dum", "Dummy")
        // A byte past ASCII is negative where char is signed.
        && !is_space('\xA0') && trim("\xA9") == "\xA9";
}
BOTH(chars)

constexpr bool numbers()
{
    return parse_unsigned("0") == 0 && parse_unsigned("18446744073709551615") == UINT64_MAX
        && !parse_unsigned("18446744073709551616") && parse_unsigned("fF", 16) == 255
        && !parse_unsigned("") && !parse_unsigned("12x") && !parse_unsigned(" 1")
        && !parse_unsigned("-1") && !parse_unsigned("+1") && !parse_unsigned("0x10", 16);
}
BOTH(numbers)

constexpr bool lines()
{
    LineReader reader("a\r\n\nb\rc\n\r\nlast");
    const auto a = reader.next();
    const auto blank = reader.next();
    const auto bare = reader.next();
    const auto crlf = reader.next();
    const auto last = reader.next();
    return a->text == "a" && a->number == 1 && blank->text.empty() && blank->number == 2
        // A CR that ends nothing is content.
        && bare->text == "b\rc" && crlf->text.empty() && last->text == "last" && last->number == 5
        && !reader.next() && !LineReader("").next();
}
BOTH(lines)

constexpr bool messages()
{
    return message("[", Hex { 0x1A00, 4 }, "sub", Hex { 0xB }, "]") == "[1A00subB]"
        && message(Hex { 0x5, 4 }, Hex { 0 }, Hex { UINT64_MAX }) == "00050FFFFFFFFFFFFFFFF"
        && message(uint8_t { 65 }, " ", INT64_MIN, " ", UINT64_MAX)
        == "65 -9223372036854775808 18446744073709551615";
}
BOTH(messages)

constexpr bool diagnostics()
{
    // Not const: GCC 15 refuses a const std::string this short in a constexpr.
    Diagnostic placed { Severity::Error, 12, 5, "no" };
    Diagnostic whole { Severity::Warning, 0, 0, "odd" };
    StaticMessage full;
    full.append(std::string(2000, 'x'));
    full.append("y");
    return to_string(placed) == "12:5: error: no" && to_string(whole) == "warning: odd"
        && has_errors(std::array { whole, placed }) && !has_errors(std::array { whole })
        && full.size() == 1024;
}
BOTH(diagnostics)

template <typename Map>
constexpr bool map_keeps_order()
{
    Map map;
    map[5] = 50;
    map[1] = 10;
    map[9] = 90;
    map[3] = 30;
    map[1] = 11;
    int previous = 0;
    for (const auto& [key, value] : map)
    {
        if (key <= previous)
        {
            return false;
        }
        previous = key;
    }
    return map.size() == 4 && map.at(1) == 11 && map.at(3) == 30 && map.at(5) == 50
        && map.at(9) == 90 && map.find(4) == map.end() && map.count(4) == 0 && map.contains(9);
}

constexpr bool vector_map()
{
    return map_keeps_order<FlatMap<int, int>>() && FlatMap<int, int> {}.empty();
}
BOTH(vector_map)

constexpr bool inplace_map()
{
    return map_keeps_order<FlatMap<int, int, InplaceVector<std::pair<int, int>, 4>>>();
}
BOTH(inplace_map)

TEST(a_full_inplace_vector_refuses)
{
    InplaceVector<int, 1> one;
    one.push_back(1);
    bool threw = false;
    try
    {
        one.push_back(2);
    }
    catch (const std::length_error&)
    {
        threw = true;
    }
    CHECK(threw);
    CHECK(one.size() == 1);
}

} // namespace
