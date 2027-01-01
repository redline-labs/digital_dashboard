// The constexpr number conversions against strtod and printf, which define the format.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>

#include "mctest/test.h"
#include "pdm_config/decimal.h"

using namespace pdm_config;

static_assert(decimal::parse("0.1978609") == 0.1978609);
static_assert(decimal::parse("1.97860900000000010e-01") == 0.1978609);
static_assert(decimal::parse("  -12.5\n") == -12.5);
static_assert(decimal::exponential(0.1) == "1.00000000000000006e-01");
static_assert(decimal::fixed(0.5, 0) == "0"); // printf's halves go to even
static_assert(decimal::general(0.0614973262) == "0.0614973");

namespace
{

std::string printed(const char* format, double value, int precision = 0)
{
    std::string out(400, '\0');
    const int n = std::string_view(format).contains('*') ? std::snprintf(out.data(), out.size(), format, precision, value)
                                                         : std::snprintf(out.data(), out.size(), format, value);
    out.resize(static_cast<size_t>(n));
    return out;
}

} // namespace

TEST(decimal_agrees_with_the_c_library)
{
    std::mt19937_64 random(1); // NOLINT: the same numbers every time
    std::uniform_real_distribution<double> magnitude(-25, 25);
    std::uniform_int_distribution<int> places(0, 6);
    int wrong = 0;
    for (int i = 0; i < 20000; ++i)
    {
        const double value = std::pow(10.0, magnitude(random)) * (i % 2 == 0 ? 1 : -1);
        const std::string full = printed("%.17e", value);
        wrong += decimal::exponential(value) != full ? 1 : 0;
        wrong += decimal::general(value) != printed("%g", value) ? 1 : 0;
        wrong += decimal::parse(full) != value ? 1 : 0;
        // Fewer digits than a double has: the nearest one has to be found.
        const std::string shorter = printed("%.*e", value, places(random) + 8);
        wrong += decimal::parse(shorter) != std::strtod(shorter.c_str(), nullptr) ? 1 : 0;

        // What a channel's value looks like in an operation's name.
        const double shown = static_cast<double>(random() % 65536) * (static_cast<double>(random() % 5000) / 10000.0);
        const int p = places(random);
        wrong += decimal::fixed(shown, p) != printed("%.*f", shown, p) ? 1 : 0;
    }
    CHECK_EQ(wrong, 0);
}

TEST(decimal_rounds_halves_to_even_in_both_directions)
{
    for (const char* text : { "9007199254740993", "9007199254740995", "1.00000000000000011102230246251565404236316680908203125",
             "0.5", "4503599627370496.5" })
    {
        const std::optional<double> ours = decimal::parse(text);
        // 54 digits is past what a configuration holds: refused, not misread.
        mctest::check(!ours || *ours == std::strtod(text, nullptr), text);
    }
    CHECK_EQ(decimal::fixed(2.5, 0), "2");
    CHECK_EQ(decimal::fixed(3.5, 0), "4");
    CHECK_EQ(decimal::fixed(0.125, 2), "0.12");
    CHECK_EQ(decimal::exponential(0.0), "0.00000000000000000e+00");
    CHECK_EQ(decimal::general(0.0), "0");
    CHECK_EQ(decimal::general(999999.5), printed("%g", 999999.5));
    CHECK_EQ(decimal::general(0.00001234), "1.234e-05");
}

TEST(decimal_refuses_what_is_no_number)
{
    for (const char* text : { "", " ", "-", ".", "e5", "1e", "1e+", "1.2.3", "0x10", "nan", "inf", "1 2", "1,5", "1e61",
             "1e-61", "1e99999999999999999999", "12345678901234567890123456789012345678901" })
    {
        mctest::check(!decimal::parse(text), std::string("refuses ") + text);
    }
    CHECK(decimal::parse(".5") == 0.5);
    CHECK(decimal::parse("5.") == 5.0);
    CHECK(decimal::parse("+1E2") == 100.0);
    CHECK(decimal::parse("000000000000000000000000000000000000000000000000000001") == 1.0);
}
