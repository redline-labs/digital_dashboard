// The VFP's arithmetic (armv7/fp.h). Every function: flush denormal inputs if FZ (IDC), process NaNs the ARM way,
// then let the host round in the FPSCR's mode and read back its exception flags, then flush a denormal result if FZ
// (UFC, and no IXC, as FPRound does).
#include "armv7/fp.h"

#include <bit>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <limits>

// GCC does not implement the pragma; in_window() below does its work there.
#if defined(__clang__)
#pragma STDC FENV_ACCESS ON
#endif

namespace sim::armv7::fp {

namespace {

constexpr uint32_t kIoc = 0x01, kDzc = 0x02, kOfc = 0x04, kUfc = 0x08, kIxc = 0x10, kIdc = 0x80;
constexpr uint32_t kDn = 0x02000000, kFz = 0x01000000, kAhp = 0x04000000;

template <class F>
struct Traits;
template <>
struct Traits<float> {
    using U = uint32_t;
    static constexpr U kSign = 0x80000000u;
    static constexpr U kExp = 0x7F800000u;
    static constexpr U kFrac = 0x007FFFFFu;
    static constexpr U kQuiet = 0x00400000u;
    static constexpr U kDefaultNaN = 0x7FC00000u;
};
template <>
struct Traits<double> {
    using U = uint64_t;
    static constexpr U kSign = 0x8000000000000000ull;
    static constexpr U kExp = 0x7FF0000000000000ull;
    static constexpr U kFrac = 0x000FFFFFFFFFFFFFull;
    static constexpr U kQuiet = 0x0008000000000000ull;
    static constexpr U kDefaultNaN = 0x7FF8000000000000ull;
};

template <class F>
bool is_nan(typename Traits<F>::U u) {
    return (u & Traits<F>::kExp) == Traits<F>::kExp && (u & Traits<F>::kFrac) != 0;
}
template <class F>
bool is_snan(typename Traits<F>::U u) {
    return is_nan<F>(u) && (u & Traits<F>::kQuiet) == 0;
}
template <class F>
bool is_denormal(typename Traits<F>::U u) {
    return (u & Traits<F>::kExp) == 0 && (u & Traits<F>::kFrac) != 0;
}
template <class F>
bool is_zero(typename Traits<F>::U u) {
    return (u & ~Traits<F>::kSign) == 0;
}
template <class F>
bool is_inf(typename Traits<F>::U u) {
    return (u & ~Traits<F>::kSign) == Traits<F>::kExp;
}

template <class F>
typename Traits<F>::U flush_in(Env e, typename Traits<F>::U u) {
    if ((e.mode & kFz) && is_denormal<F>(u)) {
        e.raise(kIdc);
        return u & Traits<F>::kSign;
    }
    return u;
}

// FPProcessNaN: a NaN operand's result.
template <class F>
typename Traits<F>::U nan_result(Env e, typename Traits<F>::U u) {
    if (is_snan<F>(u)) {
        e.raise(kIoc);
        u |= Traits<F>::kQuiet;
    }
    return (e.mode & kDn) ? Traits<F>::kDefaultNaN : u;
}

// FPProcessNaNs for two operands: true (and the result) when either is a NaN.
template <class F>
bool process_nans(Env e, typename Traits<F>::U a, typename Traits<F>::U b, typename Traits<F>::U* out) {
    if (is_snan<F>(a)) {
        *out = nan_result<F>(e, a);
        if (is_snan<F>(b)) {
            e.raise(kIoc);
        }
        return true;
    }
    if (is_snan<F>(b)) {
        *out = nan_result<F>(e, b);
        return true;
    }
    if (is_nan<F>(a)) {
        *out = nan_result<F>(e, a);
        return true;
    }
    if (is_nan<F>(b)) {
        *out = nan_result<F>(e, b);
        return true;
    }
    return false;
}

// Runs `op` in the FPSCR's rounding mode with the host's flags cleared, and returns the flags it raised as FPSCR
// bits. The host rounds to nearest outside it.
#if defined(__aarch64__)
// AArch64's FPSR holds IOC..IXC at the FPSCR's bit positions and FPCR.RMode is FPSCR.RMode, so this is an instruction
// each way. <cfenv>'s calls cost about half of all host time on the BD992's firmware; FPCR is written only for a
// mode other than round to nearest, because that write is the expensive one.
template <class Op>
uint32_t with_host_mode(uint32_t mode, Op&& op) {
    constexpr uint64_t kRMode = 0x00C00000u;
    const uint64_t rmode = mode & kRMode;
    uint64_t fpcr = 0;
    if (rmode != 0) {
        asm volatile("mrs %0, fpcr" : "=r"(fpcr)::"memory");
        asm volatile("msr fpcr, %0" ::"r"((fpcr & ~kRMode) | rmode) : "memory");
    }
    asm volatile("msr fpsr, xzr" ::: "memory");
    op();
    uint64_t fpsr = 0;
    asm volatile("mrs %0, fpsr" : "=r"(fpsr)::"memory");
    if (rmode != 0) {
        asm volatile("msr fpcr, %0" ::"r"(fpcr) : "memory");
    }
    return static_cast<uint32_t>(fpsr) & (kIoc | kDzc | kOfc | kUfc | kIxc);
}
#else
int host_mode(uint32_t mode) {
    switch ((mode >> 22) & 3) {
        case 0: return FE_TONEAREST;
        case 1: return FE_UPWARD;
        case 2: return FE_DOWNWARD;
        default: return FE_TOWARDZERO;
    }
}

template <class Op>
uint32_t with_host_mode(uint32_t mode, Op&& op) {
    std::fesetround(host_mode(mode));
    std::feclearexcept(FE_ALL_EXCEPT);
    op();
    const int raised = std::fetestexcept(FE_ALL_EXCEPT);
    std::fesetround(FE_TONEAREST);
    uint32_t bits = 0;
    if (raised & FE_INVALID) bits |= kIoc;
    if (raised & FE_DIVBYZERO) bits |= kDzc;
    if (raised & FE_OVERFLOW) bits |= kOfc;
    if (raised & FE_UNDERFLOW) bits |= kUfc;
    if (raised & FE_INEXACT) bits |= kIxc;
    return bits;
}
#endif

// An operand of arithmetic inside with_host_mode. Without FENV_ACCESS the compiler knows no reason not to do the
// arithmetic before the mode is set, or to reuse quick()'s result for the same operands; an operand read through a
// volatile only exists from here on.
template <class F>
F in_window(F x) {
#if defined(__clang__)
    return x;
#else
    volatile F opaque = x;
    return opaque;
#endif
}

// The result of host arithmetic, made ARM's: a NaN the host produced is an invalid operation's default NaN (x86
// would give the negative one), and with FZ a result that was tiny before rounding becomes a zero of its sign with
// Underflow alone raised (FPRound). The host reports tininess as Underflow -- before rounding on an AArch64 host, as
// ARM does -- or, for an exact tiny result, by producing a denormal.
template <class F>
typename Traits<F>::U finish(Env e, F r, uint32_t raised) {
    using U = typename Traits<F>::U;
    const U u = std::bit_cast<U>(r);
    if (is_nan<F>(u)) {
        e.raise(raised | kIoc);
        return Traits<F>::kDefaultNaN;
    }
    if ((e.mode & kFz) && (is_denormal<F>(u) || (raised & kUfc) != 0)) {
        e.raise((raised & ~(kIxc | kUfc)) | kUfc);
        return u & Traits<F>::kSign;
    }
    e.raise(raised);
    return u;
}

// Add, subtract and multiply in round to nearest without touching the host's status register, whose every access
// serialises the pipeline and cost more than the arithmetic. The rounding error is exact -- TwoSum for a sum, an fma
// for a product -- so it says whether the result was inexact, which is the only flag these can raise away from
// overflow and underflow. Anything near either edge, where the error term is not exact, returns false and takes the
// host-flag path. The host rounds to nearest outside with_host_mode, so `fn` here does too.
enum class Kind : uint8_t { Add, Sub, Mul, Other };

template <class F>
bool quick(Env e, Kind kind, F x, F y, typename Traits<F>::U* out) {
    constexpr uint32_t kRMode = 0x00C00000u;
    if ((e.mode & kRMode) != 0 || !std::isfinite(x) || !std::isfinite(y)) {
        return false;
    }
    F r = 0, err = 0;
    switch (kind) {
        case Kind::Sub: y = -y; [[fallthrough]];
        case Kind::Add: {
            r = x + y;
            const F yy = r - x;
            err = (x - (r - yy)) + (y - yy);
            break;
        }
        case Kind::Mul:
            r = x * y;
            // the residual is exact above this; below it the product may have lost bits to underflow
            if (std::fabs(r) < std::numeric_limits<F>::min() / std::numeric_limits<F>::epsilon() * 4) {
                if (r != 0 || (x != 0 && y != 0)) {
                    return false;
                }
            }
            err = std::fma(x, y, -r);
            break;
        case Kind::Other: return false;
    }
    if (!std::isfinite(r) || (r != 0 && std::fabs(r) < std::numeric_limits<F>::min())) {
        return false;
    }
    *out = finish<F>(e, r, err != 0 ? kIxc : 0u);
    return true;
}

template <class F, class Fn>
typename Traits<F>::U binary(Env e, typename Traits<F>::U a, typename Traits<F>::U b, Fn&& fn, Kind kind = Kind::Other) {
    using U = typename Traits<F>::U;
    a = flush_in<F>(e, a);
    b = flush_in<F>(e, b);
    U nan = 0;
    if (process_nans<F>(e, a, b, &nan)) {
        return nan;
    }
    const F x = std::bit_cast<F>(a);
    const F y = std::bit_cast<F>(b);
    if (U out = 0; quick<F>(e, kind, x, y, &out)) {
        return out;
    }
    volatile F r = 0;
    const uint32_t raised = with_host_mode(e.mode, [&] { r = fn(in_window(x), in_window(y)); });
    return finish<F>(e, r, raised);
}

template <class F>
typename Traits<F>::U square_root(Env e, typename Traits<F>::U a) {
    a = flush_in<F>(e, a);
    if (is_nan<F>(a)) {
        return nan_result<F>(e, a);
    }
    if (is_zero<F>(a)) {
        return a;
    }
    if (a & Traits<F>::kSign) {
        e.raise(kIoc);
        return Traits<F>::kDefaultNaN;
    }
    const F x = std::bit_cast<F>(a);
    volatile F r = 0;
    const uint32_t raised = with_host_mode(e.mode, [&] { r = std::sqrt(in_window(x)); });
    return finish<F>(e, r, raised);
}

template <class F>
uint32_t compare(Env e, typename Traits<F>::U a, typename Traits<F>::U b, bool signal_qnan) {
    a = flush_in<F>(e, a);
    b = flush_in<F>(e, b);
    if (is_nan<F>(a) || is_nan<F>(b)) {
        if (signal_qnan || is_snan<F>(a) || is_snan<F>(b)) {
            e.raise(kIoc);
        }
        return 0x3;  // unordered: C V
    }
    const F x = std::bit_cast<F>(a);
    const F y = std::bit_cast<F>(b);
    if (x == y) {
        return 0x6;  // Z C
    }
    return x < y ? 0x8 : 0x2;  // N; C
}

// Rounds a double to an integral value in `mode` (exact: the double holds every value this sees exactly).
double round_integral(double v, uint32_t mode, bool round_zero) {
    if (round_zero) {
        return std::trunc(v);
    }
    switch ((mode >> 22) & 3) {
        case 0: {
            const double f = std::floor(v);
            const double diff = v - f;
            if (diff > 0.5) return f + 1;
            if (diff < 0.5) return f;
            return std::fmod(f, 2.0) == 0 ? f : f + 1;  // ties to even
        }
        case 1: return std::ceil(v);
        case 2: return std::floor(v);
        default: return std::trunc(v);
    }
}

template <class F>
uint32_t to_fixed(Env e, typename Traits<F>::U a, unsigned fbits, unsigned width, bool is_unsigned, bool round_zero) {
    a = flush_in<F>(e, a);
    if (is_nan<F>(a)) {
        e.raise(kIoc);
        return 0;
    }
    const double v = double(std::bit_cast<F>(a)) * std::ldexp(1.0, int(fbits));
    const double r = round_integral(v, e.mode, round_zero);
    const double hi = is_unsigned ? std::ldexp(1.0, int(width)) - 1 : std::ldexp(1.0, int(width - 1)) - 1;
    const double lo = is_unsigned ? 0.0 : -std::ldexp(1.0, int(width - 1));
    double sat = r;
    if (r > hi) {
        sat = hi;
        e.raise(kIoc);
    } else if (r < lo) {
        sat = lo;
        e.raise(kIoc);
    } else if (r != v) {
        e.raise(kIxc);
    }
    const int64_t iv = static_cast<int64_t>(sat);  // in range by the saturation above
    const uint32_t mask = width == 32 ? 0xFFFFFFFFu : (uint32_t(1) << width) - 1;
    uint32_t bits = static_cast<uint32_t>(iv) & mask;
    if (!is_unsigned && width < 32 && (bits >> (width - 1)) & 1) {
        bits |= ~mask;  // sign-extended into the register
    }
    return bits;
}

double fixed_value(uint32_t v, unsigned fbits, unsigned width, bool is_unsigned) {
    int64_t i = 0;
    if (width == 16) {
        i = is_unsigned ? int64_t(v & 0xFFFF) : int64_t(int16_t(uint16_t(v)));
    } else {
        i = is_unsigned ? int64_t(v) : int64_t(int32_t(v));
    }
    return std::ldexp(double(i), -int(fbits));
}

}  // namespace

uint32_t add32(Env e, uint32_t a, uint32_t b) { return binary<float>(e, a, b, [](float x, float y) { return x + y; }, Kind::Add); }
uint32_t sub32(Env e, uint32_t a, uint32_t b) { return binary<float>(e, a, b, [](float x, float y) { return x - y; }, Kind::Sub); }
uint32_t mul32(Env e, uint32_t a, uint32_t b) { return binary<float>(e, a, b, [](float x, float y) { return x * y; }, Kind::Mul); }
uint32_t div32(Env e, uint32_t a, uint32_t b) { return binary<float>(e, a, b, [](float x, float y) { return x / y; }); }
uint32_t sqrt32(Env e, uint32_t a) { return square_root<float>(e, a); }
uint64_t add64(Env e, uint64_t a, uint64_t b) { return binary<double>(e, a, b, [](double x, double y) { return x + y; }, Kind::Add); }
uint64_t sub64(Env e, uint64_t a, uint64_t b) { return binary<double>(e, a, b, [](double x, double y) { return x - y; }, Kind::Sub); }
uint64_t mul64(Env e, uint64_t a, uint64_t b) { return binary<double>(e, a, b, [](double x, double y) { return x * y; }, Kind::Mul); }
uint64_t div64(Env e, uint64_t a, uint64_t b) { return binary<double>(e, a, b, [](double x, double y) { return x / y; }); }
uint64_t sqrt64(Env e, uint64_t a) { return square_root<double>(e, a); }

uint32_t compare32(Env e, uint32_t a, uint32_t b, bool signal_qnan) { return compare<float>(e, a, b, signal_qnan); }
uint32_t compare64(Env e, uint64_t a, uint64_t b, bool signal_qnan) { return compare<double>(e, a, b, signal_qnan); }

uint64_t f32_to_f64(Env e, uint32_t a) {
    a = flush_in<float>(e, a);
    if (is_nan<float>(a)) {
        if (is_snan<float>(a)) {
            e.raise(kIoc);
        }
        if (e.mode & kDn) {
            return Traits<double>::kDefaultNaN;
        }
        return (uint64_t(a & 0x80000000u) << 32) | 0x7FF8000000000000ull | (uint64_t(a & 0x003FFFFF) << 29);
    }
    return std::bit_cast<uint64_t>(double(std::bit_cast<float>(a)));
}

uint32_t f64_to_f32(Env e, uint64_t a) {
    a = flush_in<double>(e, a);
    if (is_nan<double>(a)) {
        if (is_snan<double>(a)) {
            e.raise(kIoc);
        }
        if (e.mode & kDn) {
            return Traits<float>::kDefaultNaN;
        }
        return uint32_t(a >> 32 & 0x80000000u) | 0x7FC00000u | uint32_t((a >> 29) & 0x003FFFFF);
    }
    const double x = std::bit_cast<double>(a);
    volatile float r = 0;
    const uint32_t raised = with_host_mode(e.mode, [&] { r = static_cast<float>(in_window(x)); });
    return finish<float>(e, r, raised);
}

uint32_t f32_to_fixed(Env e, uint32_t a, unsigned fbits, unsigned width, bool is_unsigned, bool round_zero) {
    return to_fixed<float>(e, a, fbits, width, is_unsigned, round_zero);
}
uint32_t f64_to_fixed(Env e, uint64_t a, unsigned fbits, unsigned width, bool is_unsigned, bool round_zero) {
    return to_fixed<double>(e, a, fbits, width, is_unsigned, round_zero);
}

uint32_t fixed_to_f32(Env e, uint32_t v, unsigned fbits, unsigned width, bool is_unsigned) {
    const double x = fixed_value(v, fbits, width, is_unsigned);
    volatile float r = 0;
    const uint32_t raised = with_host_mode(e.mode, [&] { r = static_cast<float>(in_window(x)); });
    return finish<float>(e, r, raised);
}
uint64_t fixed_to_f64(Env e, uint32_t v, unsigned fbits, unsigned width, bool is_unsigned) {
    return finish<double>(e, fixed_value(v, fbits, width, is_unsigned), 0);
}

uint16_t f32_to_f16(Env e, uint32_t a) {
    a = flush_in<float>(e, a);
    const bool ahp = (e.mode & kAhp) != 0;
    const uint16_t sign = static_cast<uint16_t>((a >> 16) & 0x8000);
    if (is_nan<float>(a)) {
        if (ahp) {
            e.raise(kIoc);
            return sign;
        }
        if (is_snan<float>(a)) {
            e.raise(kIoc);
        }
        if (e.mode & kDn) {
            return 0x7E00;
        }
        return static_cast<uint16_t>(sign | 0x7E00 | ((a >> 13) & 0x01FF));
    }
    if (is_inf<float>(a)) {
        if (ahp) {
            e.raise(kIoc);
            return static_cast<uint16_t>(sign | 0x7FFF);
        }
        return static_cast<uint16_t>(sign | 0x7C00);
    }
    if (is_zero<float>(a)) {
        return sign;
    }
    const double mag = std::fabs(double(std::bit_cast<float>(a)));
    int exp = 0;
    std::frexp(mag, &exp);       // mag = f * 2^exp, f in [0.5, 1)
    int e_unbiased = exp - 1;    // mag in [2^e, 2^(e+1))
    if (e_unbiased < -14) {
        e_unbiased = -14;
    }
    // The value in units of the target's quantum, rounded in the FPSCR's mode (direction by the sign).
    const double units = std::ldexp(mag, 10 - e_unbiased);
    // On a negative value's magnitude, toward +inf is toward zero and toward -inf is up.
    uint32_t mode = e.mode;
    if (sign != 0 && ((mode >> 22) & 3) == 1) {
        mode = (mode & ~0x00C00000u) | 0x00C00000u;
    } else if (sign != 0 && ((mode >> 22) & 3) == 2) {
        mode = (mode & ~0x00C00000u) | 0x00400000u;
    }
    double r = round_integral(units, mode, false);
    const bool inexact = r != units;
    if (r >= 2048) {
        r /= 2;  // carried into the next binade (r is a power of two here, so this is exact)
        ++e_unbiased;
    }
    const int max_exp = ahp ? 16 : 15;
    if (e_unbiased > max_exp) {
        if (ahp) {
            e.raise(kIoc);
            return static_cast<uint16_t>(sign | 0x7FFF);
        }
        e.raise(kOfc | kIxc);
        const uint32_t rm = (e.mode >> 22) & 3;
        const bool to_inf = rm == 0 || (rm == 1 && sign == 0) || (rm == 2 && sign != 0);
        return static_cast<uint16_t>(sign | (to_inf ? 0x7C00 : 0x7BFF));
    }
    const auto ri = static_cast<uint32_t>(r);
    uint16_t bits = 0;
    if (ri < 1024) {  // subnormal (e_unbiased is -14)
        bits = static_cast<uint16_t>(ri);
        if (inexact) {
            e.raise(kUfc);
        }
    } else {
        bits = static_cast<uint16_t>((uint32_t(e_unbiased + 15) << 10) | (ri - 1024));
    }
    if (inexact) {
        e.raise(kIxc);
    }
    return static_cast<uint16_t>(sign | bits);
}

uint32_t f16_to_f32(Env e, uint16_t h) {
    const uint32_t sign = uint32_t(h & 0x8000) << 16;
    const uint32_t exp = (h >> 10) & 0x1F;
    const uint32_t frac = h & 0x3FF;
    const bool ahp = (e.mode & kAhp) != 0;
    if (exp == 31 && !ahp) {
        if (frac == 0) {
            return sign | 0x7F800000u;
        }
        if ((frac & 0x200) == 0) {
            e.raise(kIoc);
        }
        if (e.mode & kDn) {
            return Traits<float>::kDefaultNaN;
        }
        return sign | 0x7FC00000u | (frac << 13);
    }
    const double v = exp == 0 ? std::ldexp(double(frac), -24) : std::ldexp(double(frac | 0x400), int(exp) - 25);
    return sign | std::bit_cast<uint32_t>(static_cast<float>(v));
}

namespace {

// RecipEstimate / RecipSqrtEstimate (A2.7.? pseudocode): `a` in [0.5, 1) or [0.25, 1).
double recip_estimate(double a) {
    a = (std::floor(a * 512.0) + 0.5) / 512.0;
    const double r = 1.0 / a;
    return std::floor(r * 256.0 + 0.5) / 256.0;
}
double recip_sqrt_estimate(double a) {
    if (a < 0.5) {
        a = (std::floor(a * 512.0) + 0.5) / 512.0;
    } else {
        a = (std::floor(a * 256.0) + 0.5) / 256.0;
    }
    const double r = 1.0 / std::sqrt(a);
    return std::floor(r * 256.0 + 0.5) / 256.0;
}
uint64_t dbits(double d) {
    return std::bit_cast<uint64_t>(d);
}

}  // namespace

uint32_t recip_estimate32(Env e, uint32_t a) {
    a = flush_in<float>(e, a);
    const uint32_t sign = a & 0x80000000u;
    if (is_nan<float>(a)) {
        return nan_result<float>(e, a);
    }
    if (is_inf<float>(a)) {
        return sign;
    }
    if (is_zero<float>(a)) {
        e.raise(kDzc);
        return sign | 0x7F800000u;
    }
    const uint32_t exp = (a >> 23) & 0xFF;
    if (exp == 0 && (a & 0x007FFFFF) < 0x00200000) {  // |a| < 2^-128: the reciprocal overflows
        e.raise(kOfc | kIxc);
        return sign | 0x7F800000u;
    }
    if (exp >= 253) {
        e.raise(kUfc);
        return sign;
    }
    const double dp = std::bit_cast<double>((uint64_t(0x3FE) << 52) | (uint64_t(a & 0x007FFFFF) << 29));
    const uint64_t est = dbits(recip_estimate(dp));
    const uint32_t result_exp = 253 - exp;
    return sign | (result_exp << 23) | uint32_t((est >> 29) & 0x007FFFFF);
}

uint32_t rsqrt_estimate32(Env e, uint32_t a) {
    a = flush_in<float>(e, a);
    if (is_nan<float>(a)) {
        return nan_result<float>(e, a);
    }
    if (is_zero<float>(a)) {
        e.raise(kDzc);
        return (a & 0x80000000u) | 0x7F800000u;
    }
    if (a & 0x80000000u) {
        e.raise(kIoc);
        return Traits<float>::kDefaultNaN;
    }
    if (is_inf<float>(a)) {
        return 0;
    }
    const uint32_t exp = (a >> 23) & 0xFF;
    const uint64_t prefix = (a & 0x00800000u) == 0 ? 0x3FE : 0x3FD;
    const double dp = std::bit_cast<double>((prefix << 52) | (uint64_t(a & 0x007FFFFF) << 29));
    const uint64_t est = dbits(recip_sqrt_estimate(dp));
    const uint32_t result_exp = (380 - exp) / 2;
    return (result_exp << 23) | uint32_t((est >> 29) & 0x007FFFFF);
}

uint32_t recip_step32(Env e, uint32_t a, uint32_t b) {
    a = flush_in<float>(e, a);
    b = flush_in<float>(e, b);
    uint32_t nan = 0;
    if (process_nans<float>(e, a, b, &nan)) {
        return nan;
    }
    if ((is_inf<float>(a) && is_zero<float>(b)) || (is_zero<float>(a) && is_inf<float>(b))) {
        return 0x40000000u;  // 2.0
    }
    const uint32_t product = mul32(e, a, b);
    return sub32(e, 0x40000000u, product);
}

uint32_t rsqrt_step32(Env e, uint32_t a, uint32_t b) {
    a = flush_in<float>(e, a);
    b = flush_in<float>(e, b);
    uint32_t nan = 0;
    if (process_nans<float>(e, a, b, &nan)) {
        return nan;
    }
    if ((is_inf<float>(a) && is_zero<float>(b)) || (is_zero<float>(a) && is_inf<float>(b))) {
        return 0x3FC00000u;  // 1.5
    }
    const uint32_t product = mul32(e, a, b);
    if (is_nan<float>(product)) {
        return product;
    }
    // (3 - product) / 2: the halving is exact (short of a denormal result, which the standard FPSCR flushes anyway),
    // so this is the one rounding of the subtraction, with its flags.
    const float pf = std::bit_cast<float>(product);
    volatile float r = 0;
    const uint32_t raised = with_host_mode(e.mode, [&] { r = (3.0f - in_window(pf)) * 0.5f; });
    return finish<float>(e, r, raised);
}

uint32_t recip_estimate_u32(uint32_t a) {
    if ((a & 0x80000000u) == 0) {
        return 0xFFFFFFFFu;
    }
    const double dp = std::bit_cast<double>((uint64_t(0x3FE) << 52) | (uint64_t(a & 0x7FFFFFFF) << 21));
    const uint64_t est = dbits(recip_estimate(dp));
    return 0x80000000u | uint32_t((est >> 21) & 0x7FFFFFFF);
}

uint32_t rsqrt_estimate_u32(uint32_t a) {
    if ((a & 0xC0000000u) == 0) {
        return 0xFFFFFFFFu;
    }
    uint64_t bits = 0;
    if (a & 0x80000000u) {
        bits = (uint64_t(0x3FE) << 52) | (uint64_t(a & 0x7FFFFFFF) << 21);
    } else {
        bits = (uint64_t(0x3FD) << 52) | (uint64_t(a & 0x3FFFFFFF) << 22);
    }
    const uint64_t est = dbits(recip_sqrt_estimate(std::bit_cast<double>(bits)));
    return 0x80000000u | uint32_t((est >> 21) & 0x7FFFFFFF);
}

uint32_t max32(Env e, uint32_t a, uint32_t b) {
    a = flush_in<float>(e, a);
    b = flush_in<float>(e, b);
    uint32_t nan = 0;
    if (process_nans<float>(e, a, b, &nan)) {
        return nan;
    }
    if (is_zero<float>(a) && is_zero<float>(b)) {
        return a & b;  // +0 unless both are -0
    }
    return std::bit_cast<float>(a) > std::bit_cast<float>(b) ? a : b;
}

uint32_t min32(Env e, uint32_t a, uint32_t b) {
    a = flush_in<float>(e, a);
    b = flush_in<float>(e, b);
    uint32_t nan = 0;
    if (process_nans<float>(e, a, b, &nan)) {
        return nan;
    }
    if (is_zero<float>(a) && is_zero<float>(b)) {
        return a | b;  // -0 if either is
    }
    return std::bit_cast<float>(a) < std::bit_cast<float>(b) ? a : b;
}

bool eq32(Env e, uint32_t a, uint32_t b) {
    a = flush_in<float>(e, a);
    b = flush_in<float>(e, b);
    if (is_nan<float>(a) || is_nan<float>(b)) {
        if (is_snan<float>(a) || is_snan<float>(b)) {
            e.raise(kIoc);
        }
        return false;
    }
    return std::bit_cast<float>(a) == std::bit_cast<float>(b);
}

bool ge32(Env e, uint32_t a, uint32_t b) {
    a = flush_in<float>(e, a);
    b = flush_in<float>(e, b);
    if (is_nan<float>(a) || is_nan<float>(b)) {
        e.raise(kIoc);
        return false;
    }
    return std::bit_cast<float>(a) >= std::bit_cast<float>(b);
}

bool gt32(Env e, uint32_t a, uint32_t b) {
    a = flush_in<float>(e, a);
    b = flush_in<float>(e, b);
    if (is_nan<float>(a) || is_nan<float>(b)) {
        e.raise(kIoc);
        return false;
    }
    return std::bit_cast<float>(a) > std::bit_cast<float>(b);
}

}  // namespace sim::armv7::fp
