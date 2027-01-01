// SPDX-License-Identifier: GPL-3.0-or-later
//
// Decimal text to double and back, exactly rounded and constexpr. std::from_chars
// and printf do the same for doubles, but not in a constant expression, and the
// .pdm format is defined by what printf("%.17e") writes. Tested against both.
//
// Only what a configuration holds: up to 40 digits, exponents within +-60.
#ifndef PDM_CONFIG_DECIMAL_H
#define PDM_CONFIG_DECIMAL_H

#include <algorithm>
#include <array>
#include <bit>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace pdm_config::decimal
{

// std::to_string, which is not constexpr yet.
constexpr std::string integer(uint64_t value)
{
    std::string out;
    do
    {
        out.insert(out.begin(), static_cast<char>('0' + value % 10));
        value /= 10;
    } while (value != 0);
    return out;
}

namespace detail
{

// An unsigned integer with room for everything below: 10^100 * 2^64 * 2^400.
class Wide
{
public:
    constexpr explicit Wide(uint64_t value = 0)
    {
        limbs_[0] = static_cast<uint32_t>(value);
        limbs_[1] = static_cast<uint32_t>(value >> 32);
    }

    constexpr Wide& multiply_add(uint32_t factor, uint32_t add)
    {
        uint64_t carry = add;
        for (uint32_t& limb : limbs_)
        {
            carry += uint64_t { limb } * factor;
            limb = static_cast<uint32_t>(carry);
            carry >>= 32;
        }
        return *this;
    }

    constexpr Wide& scale_by_ten(int power)
    {
        for (; power > 0; --power)
        {
            multiply_add(10, 0);
        }
        return *this;
    }

    constexpr Wide& shift_left(int bits)
    {
        const size_t whole = static_cast<size_t>(bits) / 32;
        const int part = bits % 32;
        for (size_t i = kLimbs; i-- > 0;)
        {
            uint64_t value = i >= whole ? uint64_t { limbs_[i - whole] } << part : 0;
            if (i > whole)
            {
                value |= (uint64_t { limbs_[i - whole - 1] } << part) >> 32;
            }
            limbs_[i] = static_cast<uint32_t>(value);
        }
        return *this;
    }

    constexpr Wide& subtract(const Wide& other)
    {
        uint64_t borrow = 0;
        for (size_t i = 0; i < kLimbs; ++i)
        {
            const uint64_t difference = uint64_t { limbs_[i] } - other.limbs_[i] - borrow;
            limbs_[i] = static_cast<uint32_t>(difference);
            borrow = (difference >> 32) & 1;
        }
        return *this;
    }

    constexpr int bit_length() const
    {
        for (size_t i = kLimbs; i-- > 0;)
        {
            if (limbs_[i] != 0)
            {
                return static_cast<int>(32 * i) + std::bit_width(limbs_[i]);
            }
        }
        return 0;
    }

    constexpr std::strong_ordering operator<=>(const Wide& other) const
    {
        for (size_t i = kLimbs; i-- > 0;)
        {
            if (limbs_[i] != other.limbs_[i])
            {
                return limbs_[i] <=> other.limbs_[i];
            }
        }
        return std::strong_ordering::equal;
    }
    constexpr bool operator==(const Wide& other) const = default;

private:
    static constexpr size_t kLimbs = 28;
    std::array<uint32_t, kLimbs> limbs_ {};
};

struct Quotient
{
    uint64_t whole = 0;
    // How the remainder compares with half the divisor.
    std::strong_ordering half = std::strong_ordering::less;
};

// The quotient has to fit 64 bits.
constexpr Quotient divide(Wide numerator, Wide divisor)
{
    Quotient out;
    const int steps = std::max(0, numerator.bit_length() - divisor.bit_length() + 1);
    Wide shifted = divisor;
    shifted.shift_left(steps);
    // Doubling the remainder each step keeps the divisor where it is.
    Wide rest = numerator;
    for (int i = 0; i <= steps; ++i)
    {
        out.whole <<= 1;
        if (rest >= shifted)
        {
            rest.subtract(shifted);
            out.whole |= 1;
        }
        if (i < steps)
        {
            rest.shift_left(1);
        }
    }
    rest.shift_left(1);
    out.half = rest <=> shifted;
    return out;
}

constexpr uint64_t round_half_even(const Quotient& q)
{
    const bool up = q.half == std::strong_ordering::greater || (q.half == std::strong_ordering::equal && (q.whole & 1) != 0);
    return q.whole + (up ? 1 : 0);
}

// round(|value| * 10^power); the result has to fit 64 bits.
constexpr uint64_t scaled(double value, int power)
{
    const uint64_t bits = std::bit_cast<uint64_t>(value);
    const int biased = static_cast<int>((bits >> 52) & 0x7FF);
    if (biased == 0)
    {
        return 0; // zero, and the subnormals nothing here produces
    }
    const int exponent = biased - 1075;
    Wide numerator((bits & ((uint64_t { 1 } << 52) - 1)) | (uint64_t { 1 } << 52));
    Wide divisor(1);
    numerator.scale_by_ten(power);
    divisor.scale_by_ten(-power);
    (exponent >= 0 ? numerator : divisor).shift_left(exponent >= 0 ? exponent : -exponent);
    return round_half_even(divide(numerator, divisor));
}

struct Scientific
{
    std::string digits; // `count` of them, the point after the first
    int exponent = 0;
};

constexpr Scientific scientific(double value, int count)
{
    if (value == 0.0)
    {
        return { std::string(static_cast<size_t>(count), '0'), 0 };
    }
    // floor(log10) from the binary exponent is right or one low.
    const int binary = static_cast<int>((std::bit_cast<uint64_t>(value) >> 52) & 0x7FF) - 1023;
    int exponent = binary * 30103 / 100000 - (binary < 0 ? 1 : 0);
    for (;; ++exponent)
    {
        std::string digits = integer(scaled(value, count - 1 - exponent));
        if (digits.size() == static_cast<size_t>(count))
        {
            return { digits, exponent };
        }
    }
}

constexpr std::string exponent_text(int exponent)
{
    std::string digits = integer(static_cast<uint64_t>(exponent < 0 ? -exponent : exponent));
    return (exponent < 0 ? "e-" : "e+") + (digits.size() < 2 ? "0" + digits : digits);
}

} // namespace detail

// The double nearest to `text`, or nothing if it is not a number of a size that
// belongs in a configuration.
constexpr std::optional<double> parse(std::string_view text)
{
    constexpr std::string_view kSpace = " \t\r\n";
    while (!text.empty() && kSpace.contains(text.front()))
    {
        text.remove_prefix(1);
    }
    while (!text.empty() && kSpace.contains(text.back()))
    {
        text.remove_suffix(1);
    }
    size_t at = 0;
    const auto next_is = [&](char a, char b) { return at < text.size() && (text[at] == a || text[at] == b); };
    const auto digit = [&] { return at < text.size() && text[at] >= '0' && text[at] <= '9'; };

    const bool negative = next_is('-', '-');
    at += next_is('-', '+') ? 1U : 0U;

    detail::Wide numerator;
    int digits = 0;      // significant ones
    bool any = false;
    int exponent = 0;
    bool fraction = false;
    for (;; ++at)
    {
        if (!fraction && next_is('.', '.'))
        {
            fraction = true;
            continue;
        }
        if (!digit())
        {
            break;
        }
        any = true;
        numerator.multiply_add(10, static_cast<uint32_t>(text[at] - '0'));
        digits += (digits > 0 || text[at] != '0') ? 1 : 0;
        exponent -= fraction ? 1 : 0;
        if (digits > 40 || exponent < -60)
        {
            return std::nullopt;
        }
    }
    if (!any)
    {
        return std::nullopt;
    }
    if (next_is('e', 'E'))
    {
        ++at;
        const bool down = next_is('-', '-');
        at += next_is('-', '+') ? 1U : 0U;
        if (!digit())
        {
            return std::nullopt;
        }
        int written = 0;
        for (; digit(); ++at)
        {
            written = std::min(written * 10 + (text[at] - '0'), 1000);
        }
        if (written > 60)
        {
            return std::nullopt;
        }
        exponent += down ? -written : written;
    }
    if (at != text.size())
    {
        return std::nullopt;
    }
    if (digits == 0)
    {
        return negative ? -0.0 : 0.0;
    }

    detail::Wide divisor(1);
    numerator.scale_by_ten(exponent);
    divisor.scale_by_ten(-exponent);
    // Scaled so that the quotient is the 53-bit mantissa. The first guess gives
    // one or two bits more.
    int shift = 54 - (numerator.bit_length() - divisor.bit_length());
    const auto quotient = [&](int by) {
        detail::Wide n = numerator;
        detail::Wide d = divisor;
        (by >= 0 ? n : d).shift_left(by >= 0 ? by : -by);
        return detail::divide(n, d);
    };
    detail::Quotient q = quotient(shift);
    while (std::bit_width(q.whole) > 53)
    {
        q = quotient(--shift);
    }
    uint64_t mantissa = detail::round_half_even(q);
    if (std::bit_width(mantissa) > 53)
    {
        mantissa >>= 1;
        --shift;
    }
    const uint64_t biased = static_cast<uint64_t>(1075 - shift);
    return std::bit_cast<double>((uint64_t { negative } << 63) | (biased << 52) |
                                 (mantissa & ((uint64_t { 1 } << 52) - 1)));
}

// printf("%.17e").
constexpr std::string exponential(double value)
{
    const detail::Scientific s = detail::scientific(value < 0 ? -value : value, 18);
    return (value < 0 ? "-" : "") + s.digits.substr(0, 1) + "." + s.digits.substr(1) + detail::exponent_text(s.exponent);
}

// printf("%.*f"), for values below 10^19 once scaled by 10^places.
constexpr std::string fixed(double value, int places)
{
    std::string digits = integer(detail::scaled(value, places));
    const size_t after = static_cast<size_t>(places);
    if (digits.size() <= after)
    {
        digits.insert(0, after + 1 - digits.size(), '0');
    }
    if (places > 0)
    {
        digits.insert(digits.size() - after, ".");
    }
    return (value < 0 ? "-" : "") + digits;
}

// printf("%g").
constexpr std::string general(double value)
{
    const detail::Scientific s = detail::scientific(value < 0 ? -value : value, 6);
    std::string digits = s.digits;
    while (digits.size() > 1 && digits.back() == '0')
    {
        digits.pop_back();
    }
    std::string out = value < 0 ? "-" : "";
    if (s.exponent < -4 || s.exponent >= 6)
    {
        out += digits.substr(0, 1);
        if (digits.size() > 1)
        {
            out += "." + digits.substr(1);
        }
        return out + detail::exponent_text(s.exponent);
    }
    if (s.exponent < 0)
    {
        return out + "0." + std::string(static_cast<size_t>(-s.exponent - 1), '0') + digits;
    }
    const size_t whole = static_cast<size_t>(s.exponent) + 1;
    if (digits.size() <= whole)
    {
        return out + digits + std::string(whole - digits.size(), '0');
    }
    return out + digits.substr(0, whole) + "." + digits.substr(whole);
}

} // namespace pdm_config::decimal

#endif // PDM_CONFIG_DECIMAL_H
