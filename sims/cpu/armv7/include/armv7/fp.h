// Floating-point arithmetic with the VFP's semantics (ARMv7-A A2.7, the FP* pseudocode): NaN propagation (a
// signalling NaN wins over a quiet one, the first operand over the second, Default NaN mode), flush-to-zero of inputs
// and outputs, the FPSCR's rounding mode, and the cumulative exception flags. Advanced SIMD runs the same functions
// with the "standard FPSCR value" (DN, FZ, round to nearest) but still accumulates the flags in the real FPSCR.
//
// The host's IEEE arithmetic does the rounding (add, subtract, multiply, divide, square root and the conversions are
// correctly rounded on every host), and everything ARM defines differently is done here explicitly, so the result
// does not depend on the host. Multiply-accumulate (VMLA and friends) is two roundings, never a fused one: the A9 has
// no FMA, and the library is built with -ffp-contract=off so the compiler cannot make one either.
//
// Known host dependence: tininess for the underflow flag is whatever the host detects (ARM detects it before
// rounding; AArch64 hosts do too, x86 after). It changes UFC only for results that round up to the smallest normal.
#pragma once

#include <cstdint>

namespace sim::armv7::fp {

// The FPSCR as one operation sees it: its mode (rounding, DN, FZ, AHP) and the flags it accumulates into.
struct Env {
    uint32_t mode = 0;          // the FPSCR value whose RMode/DN/FZ/AHP bits apply
    uint32_t* flags = nullptr;  // where IOC..IDC accumulate (the real FPSCR)

    void raise(uint32_t bits) const {
        *flags |= bits;
    }
};

// The FPSCR's own mode, or the standard value Advanced SIMD uses.
inline Env vfp_env(uint32_t* fpscr) {
    return Env{*fpscr, fpscr};
}
inline Env neon_env(uint32_t* fpscr) {
    return Env{0x03000000u, fpscr};  // DN, FZ, round to nearest
}

uint32_t add32(Env e, uint32_t a, uint32_t b);
uint32_t sub32(Env e, uint32_t a, uint32_t b);
uint32_t mul32(Env e, uint32_t a, uint32_t b);
uint32_t div32(Env e, uint32_t a, uint32_t b);
uint32_t sqrt32(Env e, uint32_t a);
uint64_t add64(Env e, uint64_t a, uint64_t b);
uint64_t sub64(Env e, uint64_t a, uint64_t b);
uint64_t mul64(Env e, uint64_t a, uint64_t b);
uint64_t div64(Env e, uint64_t a, uint64_t b);
uint64_t sqrt64(Env e, uint64_t a);

// VCMP/VCMPE: the NZCV result. `signal_qnan`: VCMPE (any NaN raises Invalid Operation; VCMP only for a signalling one).
uint32_t compare32(Env e, uint32_t a, uint32_t b, bool signal_qnan);
uint32_t compare64(Env e, uint64_t a, uint64_t b, bool signal_qnan);

uint64_t f32_to_f64(Env e, uint32_t a);
uint32_t f64_to_f32(Env e, uint64_t a);

// Float -> 32-bit integer, saturating (NaN converts to 0; both raise Invalid Operation). `round_zero` overrides the
// FPSCR's rounding mode. `fbits`: fixed-point fraction bits (0 for VCVT to an integer).
uint32_t f32_to_fixed(Env e, uint32_t a, unsigned fbits, unsigned width, bool is_unsigned, bool round_zero);
uint32_t f64_to_fixed(Env e, uint64_t a, unsigned fbits, unsigned width, bool is_unsigned, bool round_zero);
// Integer/fixed -> float, in the FPSCR's rounding mode. `width`: 16 or 32 bits of the source.
uint32_t fixed_to_f32(Env e, uint32_t v, unsigned fbits, unsigned width, bool is_unsigned);
uint64_t fixed_to_f64(Env e, uint32_t v, unsigned fbits, unsigned width, bool is_unsigned);

// Half precision (VCVTB/VCVTT, VCVT.F16.F32): IEEE, or the alternative format with FPSCR.AHP.
uint16_t f32_to_f16(Env e, uint32_t a);
uint32_t f16_to_f32(Env e, uint16_t a);

// Advanced SIMD's estimates and steps (VRECPE/VRSQRTE/VRECPS/VRSQRTS, A2.7 and the FPRecipEstimate pseudocode).
uint32_t recip_estimate32(Env e, uint32_t a);
uint32_t rsqrt_estimate32(Env e, uint32_t a);
uint32_t recip_step32(Env e, uint32_t a, uint32_t b);
uint32_t rsqrt_step32(Env e, uint32_t a, uint32_t b);
uint32_t recip_estimate_u32(uint32_t a);
uint32_t rsqrt_estimate_u32(uint32_t a);

// NEON's float max/min (FPMax/FPMin) and the comparisons that return a mask.
uint32_t max32(Env e, uint32_t a, uint32_t b);
uint32_t min32(Env e, uint32_t a, uint32_t b);
bool eq32(Env e, uint32_t a, uint32_t b);
bool ge32(Env e, uint32_t a, uint32_t b);
bool gt32(Env e, uint32_t a, uint32_t b);

}  // namespace sim::armv7::fp
