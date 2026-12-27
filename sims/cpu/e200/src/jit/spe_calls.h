// The SPE operations in the one signature generated code calls: (a, b, &spefscr), a unary one taking its operand as b.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "e200/spe.h"

namespace sim::e200::jit {

using SpeFunction = uint32_t (*)(uint32_t a, uint32_t b, uint32_t* spefscr);

enum class Spe : uint8_t {
    None,
    Add, Sub, Mul, Div,
    CmpGt, CmpLt, CmpEq, TstGt, TstLt, TstEq,
    Cfsi, Cfui, Cfsf, Cfuf, Ctsi, Ctui, Ctsiz, Ctuiz, Ctsf, Ctuf,
    Count_,
};

inline constexpr std::array<SpeFunction, size_t(Spe::Count_)> kSpeFunctions = {
    nullptr,
    &spe::add, &spe::sub, &spe::mul, &spe::div,
    [](uint32_t a, uint32_t b, uint32_t* f) -> uint32_t { return spe::cmp_gt(a, b, f) ? 1 : 0; },
    [](uint32_t a, uint32_t b, uint32_t* f) -> uint32_t { return spe::cmp_lt(a, b, f) ? 1 : 0; },
    [](uint32_t a, uint32_t b, uint32_t* f) -> uint32_t { return spe::cmp_eq(a, b, f) ? 1 : 0; },
    [](uint32_t a, uint32_t b, uint32_t*) -> uint32_t { return spe::tst_gt(a, b) ? 1 : 0; },
    [](uint32_t a, uint32_t b, uint32_t*) -> uint32_t { return spe::tst_lt(a, b) ? 1 : 0; },
    [](uint32_t a, uint32_t b, uint32_t*) -> uint32_t { return spe::tst_eq(a, b) ? 1 : 0; },
    [](uint32_t, uint32_t b, uint32_t* f) { return spe::from_signed(int32_t(b), f); },
    [](uint32_t, uint32_t b, uint32_t* f) { return spe::from_unsigned(b, f); },
    [](uint32_t, uint32_t b, uint32_t* f) { return spe::from_signed_fraction(int32_t(b), f); },
    [](uint32_t, uint32_t b, uint32_t* f) { return spe::from_unsigned_fraction(b, f); },
    [](uint32_t, uint32_t b, uint32_t* f) { return spe::to_signed(b, false, f); },
    [](uint32_t, uint32_t b, uint32_t* f) { return spe::to_unsigned(b, false, f); },
    [](uint32_t, uint32_t b, uint32_t* f) { return spe::to_signed(b, true, f); },
    [](uint32_t, uint32_t b, uint32_t* f) { return spe::to_unsigned(b, true, f); },
    [](uint32_t, uint32_t b, uint32_t* f) { return spe::to_signed_fraction(b, f); },
    [](uint32_t, uint32_t b, uint32_t* f) { return spe::to_unsigned_fraction(b, f); },
};

constexpr SpeFunction function_of(Spe op) {
    return kSpeFunctions[size_t(op)];
}

}  // namespace sim::e200::jit
