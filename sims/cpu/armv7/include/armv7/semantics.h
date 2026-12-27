// What the integer instructions do, written once.
//
// perform() runs an instruction over a Domain, which decides what a value is: a number in the interpreter (interp.h),
// a node in the x86-64 JIT (jit/expressions.h), P-code for the decompiler (lift.h). The order of the statements is part
// of the meaning: an access may reach a device, or fault and leave what follows undone. The condition, and the IT
// block, are the domain's user's.
//
// A Value has 32 bits, a Long 64, a Flag is one. A domain has
//
//   gpr(n), set_gpr(n, v)                        n: 0 to 14, as the current mode has them
//   constant(number), pc()                       (pc: the instruction's own address)
//   add(a, b), subtract(a, b), step(a, number), multiply(a, b)
//   add(a, b, carry), subtract(a, b, no_borrow)  Sum; the second is a - b - 1 + no_borrow
//   carried(a, b, r), no_borrow(a, b)            of r = a + b, of a - b
//   sum_overflows(a, b), difference_overflows(a, b)          of a + b, of a - b
//   sum_overflows(a, b, r), difference_overflows(a, b, r)    where a carry went into r
//   both_bits, either_bit, one_bit(a, b)         and, or, xor
//   complement(a), extended<S>(a)                (its S low bytes, with their sign)
//   shift_left(a, n), shift_right(a, n), shift_algebraic(a, n)     n a Value: more than 31 leaves zero, or the sign
//   rotate_right(a, n)                           by n modulo 32
//   leading_zeros(a), bytes_reversed(a), bits_reversed(a)
//   saturated<kSigned>(a, bits)                  the nearest to the signed a of the numbers of so many bits
//   saturated_sum(a, b), saturated_difference(a, b)      signed, to 32 bits
//   select(flag, a, b)
//   product<kSigned>(a, b), widened<kSigned>(a), joined(high, low)          Long
//   long_sum(a, b), long_difference(a, b), low(l), middle(l), high(l)       (middle: from bit 16)
//   fits(l)                                      whether the low word, with its sign, is all of it
//   known(bool), either(f, g), both(f, g), is(f, bool), choose(f, g, h)     flags; the last is f ? g : h
//   same(f, g)
//   less<kSigned>(a, b), equal(a, b), zero(a), negative(a), bit(a, n)
//   sets_flags(in)                               a bool: 16-bit Thumb instructions do not in an IT block
//   minus(), nought(), carry(), overflow()       N, Z, C and V
//   set_carry(f), set_overflow(f), set_nz(r), set_nz_long(l)
//   note_saturation(f)                           Q, which stays set
//   greater_or_equal(k), set_greater_or_equal(k, f)      GE's four
//   aligned<S>(ea, write)                        faults if it is not, where that is asked for (SCTLR.A)
//   must_align(ea, bytes, write)                 always; both may stop the instruction, as an access may: ask stopped()
//   load<S>(ea, user), store<S>(ea, v, user)     with the zeros above; `user`: as an unprivileged program
//   mark(ea, bytes), claim(ea, bytes)            the exclusive monitors; claim is a Flag: whether they held it
//   when(flag, statements)
//   jump(in, to)                                 in the instruction set it is in. LR has been written
//   jump_if(flag, to)
//   exchange(in, to)                             in the one that `to`'s bit 0 names
//   return_from_exception(in, to)                CPSR = SPSR first; may stop
//
//
// The extension registers are 32 of 64 bits (Long), in elements of S bytes. A float is a Value and a double is a Long;
// what follows takes either. Rounding, NaNs and the FPSCR's flags are the domain's.
//
//   uses_extension(system)                       may stop: it can be off. `system`: not so for a privileged program
//   doubleword(n), set_doubleword(n, l), element(n, S, k), set_element(n, S, k, v)     (element: with the zeros above)
//   long_both(a, b), long_either(a, b), long_one(a, b), long_complement(a)       and, or, xor, not
//   repeated(v, S)                               its S low bytes, over and over: Long
//   load_elements(ea, S), store_elements(ea, S, l)       64 bits at once, but an access for each S bytes, up to 4
//   load_quadword(ea), store_quadword(ea, n), set_quadword(n, q)      only the decompiler's: of Dn and Dn+1
//   float_sum, float_difference, float_product, float_quotient(a, b)
//   float_negative(a), float_magnitude(a), float_root(a)
//   compare(a, b, any)                           to the FPSCR's N, Z, C and V; `any`: invalid for any NaN
//   take_comparison()                            and from there to the flags
//   to_double(a), to_single(l), to_half(a), from_half(v)
//   to_integer(a, {fraction, bits, is_unsigned}, truncates)      Value: the nearest there is, with its sign
//   from_integer<kDouble>(v, {fraction, bits, is_unsigned})
//   extension_register(n), set_extension_register(n, v)
//
// What is not here is not about values: the status registers, the exceptions, the hints and the coprocessors are each
// engine's own. So is what Advanced SIMD does with the elements of a register: the interpreter has that in neon.cpp,
// and P-code only its name.
#pragma once

#include <array>
#include <bit>
#include <cstdint>

#include "armv7/isa.h"

namespace sim::armv7 {

template <class Value, class Flag>
struct Sum {
    Value value;
    Flag carry;
};
// A number with so many bits below the point
struct Fixed {
    unsigned fraction = 0;
    unsigned bits = 32;
    bool is_unsigned = false;
};

// Of VMRS and VMSR: FPSID, FPSCR, MVFR1, MVFR0 and FPEXC
constexpr bool is_extension_register(uint32_t n) {
    return n == 0 || n == 1 || (n >= 6 && n <= 8);
}

// Whether an Advanced SIMD operation does the same with every bit of a register, or with 64 of them at once.
constexpr bool is_whole(const Insn& in) {
    const auto op = NeonOp(in.sub);
    return (op >= NeonOp::Vand && op <= NeonOp::Vbif) || op == NeonOp::Vmvn || op == NeonOp::Vswp ||
           ((op == NeonOp::Vadd || op == NeonOp::Vsub) && in.size == 8);
}
static_assert(int(NeonOp::Vbif) - int(NeonOp::Vand) == 7);

// Whether perform() has the instruction. It does not have LDM and STM of another mode's registers, nor the LDM that
// returns from an exception; and of Advanced SIMD only what moves things.
constexpr bool has_shared_semantics(const Insn& in) {
    switch (in.op) {
        case Op::Ldm: case Op::Stm: return !in.has(flag::kUser | flag::kReturn);
        case Op::And: case Op::Eor: case Op::Sub: case Op::Rsb: case Op::Add: case Op::Adc: case Op::Sbc: case Op::Rsc:
        case Op::Tst: case Op::Teq: case Op::Cmp: case Op::Cmn: case Op::Orr: case Op::Mov: case Op::Bic: case Op::Mvn:
        case Op::Orn: case Op::Movw: case Op::Movt: case Op::Mul: case Op::Mla: case Op::Mls: case Op::Umull:
        case Op::Umlal: case Op::Smull: case Op::Smlal: case Op::Umaal: case Op::Smulxy: case Op::Smlaxy:
        case Op::Smulwy: case Op::Smlawy: case Op::Smlalxy: case Op::Smuad: case Op::Smusd: case Op::Smlad:
        case Op::Smlsd: case Op::Smlald: case Op::Smlsld: case Op::Smmul: case Op::Smmla: case Op::Smmls: case Op::Qadd:
        case Op::Qsub: case Op::Qdadd: case Op::Qdsub: case Op::Ssat: case Op::Usat: case Op::Ssat16: case Op::Usat16:
        case Op::Parallel: case Op::Clz: case Op::Rev: case Op::Rev16: case Op::Revsh: case Op::Rbit: case Op::Sel:
        case Op::Usad8: case Op::Usada8: case Op::Pkhbt: case Op::Pkhtb: case Op::Sxtb: case Op::Sxth: case Op::Sxtb16:
        case Op::Uxtb: case Op::Uxth: case Op::Uxtb16: case Op::Bfc: case Op::Bfi: case Op::Sbfx: case Op::Ubfx:
        case Op::B: case Op::Bl: case Op::BlxImm: case Op::Bx: case Op::BlxReg: case Op::Cbz: case Op::Cbnz:
        case Op::Tbb: case Op::Tbh: case Op::Ldr: case Op::Ldrb: case Op::Ldrh: case Op::Ldrsb: case Op::Ldrsh: case Op::Ldrd:
        case Op::Str: case Op::Strb: case Op::Strh: case Op::Strd: case Op::Ldrex: case Op::Ldrexb: case Op::Ldrexh:
        case Op::Ldrexd: case Op::Strex: case Op::Strexb: case Op::Strexh: case Op::Strexd: case Op::Swp: case Op::Swpb:
        case Op::Pld: case Op::Pli: case Op::Nop: case Op::Dmb: case Op::Dsb: case Op::Isb:
        case Op::VLdr: case Op::VStr: case Op::VLdm: case Op::VStm: case Op::VMovCoreS: case Op::VMovCoreD:
        case Op::VMovCore2S: case Op::VMovCoreScalar: case Op::VMovScalarCore: case Op::VMla: case Op::VMls:
        case Op::VNmla: case Op::VNmls: case Op::VNmul: case Op::VMul: case Op::VAdd: case Op::VSub: case Op::VDiv:
        case Op::VMovImm: case Op::VMovReg: case Op::VAbs: case Op::VNeg: case Op::VSqrt: case Op::VCmp: case Op::VCmpe:
        case Op::VCvtFF: case Op::VCvtToFloat: case Op::VCvtToInt: case Op::VCvtFixed: case Op::VCvtHalf:
        case Op::NeonImm: case Op::NeonDup: case Op::NeonLdStLane: case Op::NeonLdStAll:
            return true;
        case Op::VMrs: return is_extension_register(in.imm) && (in.rd != 15 || in.imm == 1);
        case Op::VMsr: return is_extension_register(in.imm) && in.imm != 6 && in.imm != 7;
        case Op::NeonThreeSame: case Op::NeonMisc: return is_whole(in);
        case Op::NeonLdStMulti: return (in.imm & 0xF) == 1;
        case Op::Undefined: case Op::It: case Op::Clrex: case Op::Mrs: case Op::Msr: case Op::Cps: case Op::Srs:
        case Op::Rfe: case Op::Setend: case Op::Svc: case Op::Bkpt: case Op::Smc: case Op::Yield: case Op::Wfe:
        case Op::Wfi: case Op::Sev: case Op::Mcr: case Op::Mrc: case Op::Mcrr: case Op::Mrrc: case Op::NeonThreeDiff:
        case Op::NeonScalar: case Op::NeonShift: case Op::NeonExt: case Op::NeonTbl: case Op::Count_:
            return false;
    }
    return false;
}

// The PC's value as an operand: the instruction + 8 (ARM) or + 4 (Thumb).
constexpr uint32_t pc_read(uint32_t pc, bool thumb) {
    return pc + (thumb ? 4 : 8);
}

// "Always", or the unconditional space.
constexpr bool is_always(uint32_t cond) {
    return cond >= 14;
}

namespace semantics {

// Whether an instruction with this condition is to be done; not for "always".
template <class D>
[[gnu::always_inline]] constexpr auto condition(D&& d, uint32_t cond) {
    const bool holds = (cond & 1) == 0;
    switch (cond >> 1) {
        case 0: return d.is(d.nought(), holds);
        case 1: return d.is(d.carry(), holds);
        case 2: return d.is(d.minus(), holds);
        case 3: return d.is(d.overflow(), holds);
        case 4: return d.is(d.both(d.carry(), d.is(d.nought(), false)), holds);
        case 5: return d.is(d.same(d.minus(), d.overflow()), holds);
        case 6: return d.is(d.both(d.is(d.nought(), false), d.same(d.minus(), d.overflow())), holds);
        default: break;
    }
    return d.known(true);
}

// A register as an operand, the PC included.
template <class D>
[[gnu::always_inline]] constexpr auto reg(D& d, const Insn& in, unsigned n) {
    if (n == 15) [[unlikely]] {
        const uint32_t v = pc_read(d.pc(), in.has(flag::kThumb));
        return d.constant(in.has(flag::kAlignPc) ? v & ~3u : v);
    }
    return d.gpr(n);
}

// -------------------------------------------------------------------------------------------------- operand 2

template <class Value>
struct Operand {
    Value value;
    Value from{};  // before it was shifted, by
    Value amount{};
};

template <class D>
[[gnu::always_inline]] constexpr auto shifted(D& d, unsigned type, const auto& v, const auto& n) {
    switch (type) {
        case kLsl: return d.shift_left(v, n);
        case kLsr: return d.shift_right(v, n);
        case kAsr: return d.shift_algebraic(v, n);
        case kRor: return d.rotate_right(v, n);
        default: break;
    }
    return d.either_bit(d.shift_right(v, d.constant(1)), d.select(d.carry(), d.constant(0x80000000), d.constant(0)));
}
// Rm shifted by a number: 0 to 32
template <class D>
[[gnu::always_inline]] constexpr auto shifted_rm(D& d, const Insn& in, const auto& rm) {
    return in.shift_n == 0 ? rm : shifted(d, in.shift_type, rm, d.constant(in.shift_n));
}

template <class D>
[[gnu::always_inline]] constexpr auto operand2(D& d, const Insn& in) {
    using Value = decltype(d.gpr(0));
    if (in.has(flag::kImm)) {
        return Operand<Value>{d.constant(in.imm)};
    }
    const auto from = reg(d, in, in.rm);
    if (in.has(flag::kRegShift)) {
        const auto amount = d.both_bits(d.gpr(in.ra), d.constant(0xFF));
        return Operand<Value>{shifted(d, in.shift_type, from, amount), from, amount};
    }
    return Operand<Value>{shifted_rm(d, in, from), from};
}

// The last bit that the shift moved out, or the carry as it was if it moved none.
template <class D>
[[gnu::always_inline]] constexpr auto carry_out(D& d, const Insn& in, const auto& o) {
    if (in.has(flag::kImm)) {
        return in.has(flag::kImmCarry) ? d.known((in.imm >> 31) != 0) : d.carry();
    }
    if (!in.has(flag::kRegShift)) {
        if (in.shift_n == 0) {
            return d.carry();
        }
        switch (in.shift_type) {
            case kLsl: return d.bit(o.from, 32u - in.shift_n);
            case kLsr: case kAsr: return d.bit(o.from, in.shift_n - 1u);
            case kRor: return d.bit(o.value, 31);
            default: return d.bit(o.from, 0);
        }
    }
    // (an amount of zero is asked for last: what the shifts below make of it does not count)
    const auto moved = [&] [[gnu::always_inline]] {
        const auto before = [&] { return d.step(o.amount, ~0u); };
        switch (in.shift_type) {
            case kLsl: return d.bit(d.shift_right(o.from, d.subtract(d.constant(32), o.amount)), 0);
            case kLsr: return d.bit(d.shift_right(o.from, before()), 0);
            case kAsr: return d.bit(d.shift_algebraic(o.from, before()), 0);
            default: return d.bit(o.value, 31);
        }
    }();
    return d.choose(d.zero(o.amount), d.carry(), moved);
}

// ------------------------------------------------------------------------------------------- data processing

// To Rd, and the flags with it; to the PC, a jump, or with "S" the return from an exception.
template <class D>
[[gnu::always_inline]] constexpr bool result(D& d, const Insn& in, const auto& v, const auto& flags) {
    const bool sets = d.sets_flags(in);
    if (in.rd == 15) [[unlikely]] {
        if (sets || in.has(flag::kReturn)) {
            d.return_from_exception(in, v);
        } else if (in.has(flag::kThumb)) {
            d.jump(in, v);
        } else {
            d.exchange(in, v);
        }
        return true;
    }
    if (sets) {
        flags();
    }
    d.set_gpr(in.rd, v);
    return true;
}

template <class D>
[[gnu::always_inline]] constexpr void logical_flags(D& d, const Insn& in, const auto& r, const auto& o) {
    const auto c = carry_out(d, in, o);
    d.set_nz(r);
    d.set_carry(c);
}
template <class D>
[[gnu::always_inline]] constexpr bool logical(D& d, const Insn& in, const auto& r, const auto& o) {
    return result(d, in, r, [&] [[gnu::always_inline]] { logical_flags(d, in, r, o); });
}

template <class D>
[[gnu::always_inline]] constexpr void sum_flags(D& d, const auto& a, const auto& b, const auto& r) {
    d.set_nz(r);
    d.set_carry(d.carried(a, b, r));
    d.set_overflow(d.sum_overflows(a, b));
}
template <class D>
[[gnu::always_inline]] constexpr void difference_flags(D& d, const auto& a, const auto& b, const auto& r) {
    d.set_nz(r);
    d.set_carry(d.no_borrow(a, b));
    d.set_overflow(d.difference_overflows(a, b));
}
template <class D>
[[gnu::always_inline]] constexpr bool subtract(D& d, const Insn& in, const auto& a, const auto& b) {
    const auto r = d.subtract(a, b);
    return result(d, in, r, [&] [[gnu::always_inline]] { difference_flags(d, a, b, r); });
}
template <class D>
[[gnu::always_inline]] constexpr bool subtract_with_carry(D& d, const Insn& in, const auto& a, const auto& b) {
    const auto r = d.subtract(a, b, d.carry());
    return result(d, in, r.value, [&] [[gnu::always_inline]] {
        d.set_nz(r.value);
        d.set_carry(r.carry);
        d.set_overflow(d.difference_overflows(a, b, r.value));
    });
}

// ------------------------------------------------------------------------------------------------ multiplies

template <class D>
[[gnu::always_inline]] constexpr bool to_rd(D& d, const Insn& in, const auto& r) {
    d.set_gpr(in.rd, r);
    return true;
}
template <class D>
[[gnu::always_inline]] constexpr bool product_to_rd(D& d, const Insn& in, const auto& r) {
    if (d.sets_flags(in)) {
        d.set_nz(r);
    }
    return to_rd(d, in, r);
}
// RdLo = ra, RdHi = rd
template <class D>
[[gnu::always_inline]] constexpr bool long_result(D& d, const Insn& in, const auto& r) {
    if (d.sets_flags(in)) {
        d.set_nz_long(r);
    }
    d.set_gpr(in.ra, d.low(r));
    d.set_gpr(in.rd, d.high(r));
    return true;
}
template <class D>
[[gnu::always_inline]] constexpr auto accumulator(D& d, const Insn& in) {
    return d.joined(d.gpr(in.rd), d.gpr(in.ra));
}
template <class D>
[[gnu::always_inline]] constexpr auto half(D& d, const auto& v, bool top) {
    return top ? d.shift_algebraic(v, d.constant(16)) : d.template extended<2>(v);
}
// The product of a half of Rn and one of Rm
template <class D>
[[gnu::always_inline]] constexpr auto half_product(D& d, const Insn& in) {
    const auto n = half(d, d.gpr(in.rn), (in.sub & 1) != 0);
    return d.multiply(n, half(d, d.gpr(in.rm), (in.sub & 2) != 0));
}
// Both products of halves of the same side, or of the opposite ones, together
template <class D>
[[gnu::always_inline]] constexpr auto dual(D& d, const Insn& in, bool minus) {
    const auto n = d.gpr(in.rn);
    const auto m = d.gpr(in.rm);
    const bool crossed = (in.sub & 1) != 0;
    const auto first = d.template widened<true>(d.multiply(half(d, n, false), half(d, m, crossed)));
    const auto second = d.template widened<true>(d.multiply(half(d, n, true), half(d, m, !crossed)));
    return minus ? d.long_difference(first, second) : d.long_sum(first, second);
}
template <class D>
[[gnu::always_inline]] constexpr bool noting_overflow(D& d, const Insn& in, const auto& wide) {
    d.note_saturation(d.is(d.fits(wide), false));
    return to_rd(d, in, d.low(wide));
}
template <class D>
[[gnu::always_inline]] constexpr bool accumulate_noting(D& d, const Insn& in, const auto& a) {
    const auto b = d.gpr(in.ra);
    d.note_saturation(d.sum_overflows(a, b));
    return to_rd(d, in, d.add(a, b));
}
template <class D>
[[gnu::always_inline]] constexpr bool most_significant(D& d, const Insn& in, const auto& wide) {
    const bool rounds = (in.sub & 1) != 0;
    return to_rd(d, in, d.high(rounds ? d.long_sum(wide, d.joined(d.constant(0), d.constant(0x80000000))) : wide));
}

// ------------------------------------------------------------------------------------------------- saturation

template <bool kPlus, class D>
[[gnu::always_inline]] constexpr bool saturating(D& d, const Insn& in, const auto& a, const auto& b) {
    if constexpr (kPlus) {
        d.note_saturation(d.sum_overflows(a, b));
        return to_rd(d, in, d.saturated_sum(a, b));
    } else {
        d.note_saturation(d.difference_overflows(a, b));
        return to_rd(d, in, d.saturated_difference(a, b));
    }
}
template <class D>
[[gnu::always_inline]] constexpr auto doubled(D& d, const auto& v) {
    d.note_saturation(d.sum_overflows(v, v));
    return d.saturated_sum(v, v);
}
template <bool kSigned, class D>
[[gnu::always_inline]] constexpr bool saturate(D& d, const Insn& in) {
    const auto v = shifted_rm(d, in, d.gpr(in.rm));
    const auto r = d.template saturated<kSigned>(v, in.imm2);
    d.note_saturation(d.is(d.equal(v, r), false));
    return to_rd(d, in, r);
}
template <bool kSigned, class D>
[[gnu::always_inline]] constexpr bool saturate_halves(D& d, const Insn& in) {
    const auto m = d.gpr(in.rm);
    const auto first = half(d, m, false);
    const auto second = half(d, m, true);
    const auto low = d.template saturated<kSigned>(first, in.imm2);
    const auto high = d.template saturated<kSigned>(second, in.imm2);
    d.note_saturation(d.is(d.both(d.equal(first, low), d.equal(second, high)), false));
    return to_rd(d, in, d.either_bit(d.both_bits(low, d.constant(0xFFFF)), d.shift_left(high, d.constant(16))));
}

// ------------------------------------------------------------------------------------------- parts of a word

template <bool kSigned, class D>
[[gnu::always_inline]] constexpr auto lane(D& d, const auto& v, unsigned width, unsigned k) {
    const auto down = k == 0 ? v : d.shift_right(v, d.constant(width * k));
    if (kSigned) {
        return width == 8 ? d.template extended<1>(down) : d.template extended<2>(down);
    }
    return d.both_bits(down, d.constant(width == 8 ? 0xFF : 0xFFFF));
}

template <bool kSigned, class D>
[[gnu::always_inline]] constexpr bool parallel(D& d, const Insn& in) {
    const auto op = ParallelOp(in.sub % 6);
    const unsigned kind = in.sub / 6u % 3;  // 0 modular (sets GE), 1 saturating, 2 halving
    const bool bytes = op == ParallelOp::Add8 || op == ParallelOp::Sub8;
    const bool crossed = op == ParallelOp::Asx || op == ParallelOp::Sax;
    const unsigned width = bytes ? 8 : 16;
    const unsigned lanes = 32 / width;
    const auto n = d.gpr(in.rn);
    const auto m = d.gpr(in.rm);
    auto all = d.constant(0);
    for (unsigned k = 0; k < lanes; ++k) {
        // ASX subtracts below and adds above, SAX the other way around
        const bool minus = op == ParallelOp::Sub16 || op == ParallelOp::Sub8 || (op == ParallelOp::Asx && k == 0) ||
                           (op == ParallelOp::Sax && k == 1);
        const auto a = lane<kSigned>(d, n, width, k);
        const auto b = lane<kSigned>(d, m, width, crossed ? 1 - k : k);
        const auto r = minus ? d.subtract(a, b) : d.add(a, b);
        if (kind == 0) {
            const auto ge = kSigned ? d.is(d.negative(r), false)
                            : minus ? d.no_borrow(a, b)
                                    : d.template less<false>(d.constant(bytes ? 0xFF : 0xFFFF), r);
            for (unsigned bit = k * width / 8; bit < (k + 1) * width / 8; ++bit) {
                d.set_greater_or_equal(bit, ge);
            }
        }
        const auto whole = kind == 1   ? d.template saturated<kSigned>(r, width)
                           : kind == 2 ? d.shift_algebraic(r, d.constant(1))
                                       : r;
        const auto part = d.both_bits(whole, d.constant(bytes ? 0xFF : 0xFFFF));
        all = k == 0 ? part : d.either_bit(all, d.shift_left(part, d.constant(width * k)));
    }
    return to_rd(d, in, all);
}

template <class D>
[[gnu::always_inline]] constexpr bool select_bytes(D& d, const Insn& in) {
    const auto n = d.gpr(in.rn);
    const auto m = d.gpr(in.rm);
    auto all = d.constant(0);
    for (unsigned k = 0; k < 4; ++k) {
        const auto part = d.both_bits(d.select(d.greater_or_equal(k), n, m), d.constant(0xFFu << (8 * k)));
        all = k == 0 ? part : d.either_bit(all, part);
    }
    return to_rd(d, in, all);
}

template <class D>
[[gnu::always_inline]] constexpr auto byte_differences(D& d, const Insn& in) {
    const auto n = d.gpr(in.rn);
    const auto m = d.gpr(in.rm);
    auto sum = d.constant(0);
    for (unsigned k = 0; k < 4; ++k) {
        const auto a = lane<false>(d, n, 8, k);
        const auto b = lane<false>(d, m, 8, k);
        const auto one = d.select(d.template less<false>(b, a), d.subtract(a, b), d.subtract(b, a));
        sum = k == 0 ? one : d.add(sum, one);
    }
    return sum;
}

// Rm rotated, for the extends; and what Rn adds to it, if that is not the PC, which is how none is written.
template <class D>
[[gnu::always_inline]] constexpr auto rotated_rm(D& d, const Insn& in) {
    const auto m = d.gpr(in.rm);
    return in.shift_n == 0 ? m : d.rotate_right(m, d.constant(in.shift_n));
}
template <class D>
[[gnu::always_inline]] constexpr bool extended_and_added(D& d, const Insn& in, const auto& v) {
    return to_rd(d, in, in.rn == 15 ? v : d.add(d.gpr(in.rn), v));
}
template <class D>
[[gnu::always_inline]] constexpr bool halves_added(D& d, const Insn& in, const auto& low, const auto& high) {
    const auto join = [&] [[gnu::always_inline]] (const auto& l, const auto& h) {
        return d.either_bit(d.both_bits(l, d.constant(0xFFFF)), d.shift_left(h, d.constant(16)));
    };
    if (in.rn == 15) {
        return to_rd(d, in, join(low, high));
    }
    const auto n = d.gpr(in.rn);
    return to_rd(d, in, join(d.add(n, low), d.add(d.shift_right(n, d.constant(16)), high)));
}

constexpr uint32_t low_bits(uint32_t count) {
    return count >= 32 ? ~0u : (1u << count) - 1;
}
template <bool kSigned, class D>
[[gnu::always_inline]] constexpr bool field(D& d, const Insn& in) {
    const uint32_t from = in.imm2 & 0xFF;
    const uint32_t width = in.imm2 >> 8 > 32 - from ? 32 - from : in.imm2 >> 8;  // (more is UNPREDICTABLE)
    const auto n = d.gpr(in.rn);
    if constexpr (kSigned) {
        const uint32_t above = 32 - from - width;
        const auto up = above == 0 ? n : d.shift_left(n, d.constant(above));
        return to_rd(d, in, width == 32 ? up : d.shift_algebraic(up, d.constant(32 - width)));
    } else {
        const auto down = from == 0 ? n : d.shift_right(n, d.constant(from));
        return to_rd(d, in, from + width == 32 ? down : d.both_bits(down, d.constant(low_bits(width))));
    }
}

// -------------------------------------------------------------------------------------------- loads and stores

template <class Value>
struct Address {
    Value at;
    Value moved;  // what the base is afterwards, if it is written
};
template <class D>
[[gnu::always_inline]] constexpr auto address(D& d, const Insn& in) {
    const auto base = reg(d, in, in.rn);
    const auto moved = [&] [[gnu::always_inline]] {
        if (in.has(flag::kImm)) {
            return d.step(base, in.has(flag::kU) ? in.imm : 0u - in.imm);
        }
        const auto offset = shifted_rm(d, in, d.gpr(in.rm));
        return in.has(flag::kU) ? d.add(base, offset) : d.subtract(base, offset);
    }();
    return Address<decltype(d.gpr(0))>{in.has(flag::kP) ? moved : base, moved};
}
template <class D>
[[gnu::always_inline]] constexpr void write_base(D& d, const Insn& in, const auto& moved) {
    if (in.has(flag::kW) && in.rn != 15) {
        d.set_gpr(in.rn, moved);
    }
}

template <unsigned S, bool kSigned, class D>
[[gnu::always_inline]] constexpr bool load(D& d, const Insn& in) {
    const auto a = address(d, in);
    d.template aligned<S>(a.at, false);
    if (d.stopped()) {
        return true;
    }
    const auto raw = d.template load<S>(a.at, in.has(flag::kUser));
    if (d.stopped()) {
        return true;
    }
    const auto v = [&] [[gnu::always_inline]] {
        if constexpr (kSigned) {
            return d.template extended<S>(raw);
        } else {
            return raw;
        }
    }();
    write_base(d, in, a.moved);
    if (in.rd == 15) {
        d.exchange(in, v);
    } else {
        d.set_gpr(in.rd, v);
    }
    return true;
}
template <unsigned S, class D>
[[gnu::always_inline]] constexpr bool store(D& d, const Insn& in) {
    const auto a = address(d, in);
    d.template aligned<S>(a.at, true);
    if (d.stopped()) {
        return true;
    }
    d.template store<S>(a.at, reg(d, in, in.rd), in.has(flag::kUser));
    if (!d.stopped()) {
        write_base(d, in, a.moved);
    }
    return true;
}

template <class D>
[[gnu::always_inline]] constexpr bool load_two(D& d, const Insn& in) {
    const auto a = address(d, in);
    d.must_align(a.at, 4, false);
    if (d.stopped()) {
        return true;
    }
    const auto first = d.template load<4>(a.at, false);
    if (d.stopped()) {
        return true;
    }
    const auto second = d.template load<4>(d.step(a.at, 4), false);
    if (d.stopped()) {
        return true;
    }
    write_base(d, in, a.moved);
    d.set_gpr(in.rd, first);
    d.set_gpr(in.ra, second);
    return true;
}
template <class D>
[[gnu::always_inline]] constexpr bool store_two(D& d, const Insn& in) {
    const auto a = address(d, in);
    d.must_align(a.at, 4, true);
    if (d.stopped()) {
        return true;
    }
    d.template store<4>(a.at, reg(d, in, in.rd), false);
    if (d.stopped()) {
        return true;
    }
    d.template store<4>(d.step(a.at, 4), reg(d, in, in.ra), false);
    if (!d.stopped()) {
        write_base(d, in, a.moved);
    }
    return true;
}

// The lowest register at the lowest address, whichever way the base goes. One that faults in the middle has stored what
// came before, or loaded nothing.
template <bool kLoad, class D>
[[gnu::always_inline]] constexpr bool multiple(D& d, const Insn& in) {
    const auto bytes = 4 * uint32_t(std::popcount(in.reglist));
    const bool up = in.has(flag::kU);
    const bool before = in.has(flag::kP);
    const auto base = d.gpr(in.rn);
    const auto first = d.step(base, up ? (before ? 4u : 0u) : (before ? 0u : 4u) - bytes);
    const auto moved = d.step(base, up ? bytes : 0u - bytes);
    d.must_align(first, 4, !kLoad);
    if (d.stopped()) {
        return true;
    }
    std::array<decltype(d.gpr(0)), 16> values{};
    uint32_t at = 0;
    for (unsigned n = 0; n < 16; ++n) {
        if ((in.reglist & (1u << n)) == 0) {
            continue;
        }
        const auto ea = d.step(first, at);
        if constexpr (kLoad) {
            values[n] = d.template load<4>(ea, false);
        } else {
            d.template store<4>(ea, reg(d, in, n), false);
        }
        if (d.stopped()) {
            return true;
        }
        at += 4;
    }
    if (in.has(flag::kW)) {
        d.set_gpr(in.rn, moved);  // (and then what was loaded, if it is in the list)
    }
    if constexpr (kLoad) {
        for (unsigned n = 0; n < 15; ++n) {
            if ((in.reglist & (1u << n)) != 0) {
                d.set_gpr(n, values[n]);
            }
        }
        if ((in.reglist & 0x8000) != 0) {
            d.exchange(in, values[15]);
        }
    }
    return true;
}

template <unsigned S, class D>
[[gnu::always_inline]] constexpr bool load_exclusive(D& d, const Insn& in) {
    constexpr unsigned kEach = S == 8 ? 4 : S;
    const auto ea = d.step(d.gpr(in.rn), in.imm);
    d.must_align(ea, S, false);
    if (d.stopped()) {
        return true;
    }
    const auto first = d.template load<kEach>(ea, false);
    if (d.stopped()) {
        return true;
    }
    auto second = first;
    if constexpr (S == 8) {
        second = d.template load<4>(d.step(ea, 4), false);
        if (d.stopped()) {
            return true;
        }
    }
    d.mark(ea, S);
    if (d.stopped()) {
        return true;
    }
    d.set_gpr(in.rd, first);
    if constexpr (S == 8) {
        d.set_gpr(in.ra, second);
    }
    return true;
}
template <unsigned S, class D>
[[gnu::always_inline]] constexpr bool store_exclusive(D& d, const Insn& in) {
    constexpr unsigned kEach = S == 8 ? 4 : S;
    const auto ea = d.step(d.gpr(in.rn), in.imm);
    d.must_align(ea, S, true);
    if (d.stopped()) {
        return true;
    }
    const auto held = d.claim(ea, S);
    if (d.stopped()) {
        return true;
    }
    d.when(held, [&] [[gnu::always_inline]] {
        d.template store<kEach>(ea, d.gpr(in.rm), false);
        if constexpr (S == 8) {
            if (!d.stopped()) {
                d.template store<4>(d.step(ea, 4), d.gpr(in.ra), false);
            }
        }
    });
    if (!d.stopped()) {
        d.set_gpr(in.rd, d.select(held, d.constant(0), d.constant(1)));
    }
    return true;
}
template <unsigned S, class D>
[[gnu::always_inline]] constexpr bool swap(D& d, const Insn& in) {
    const auto ea = d.gpr(in.rn);
    const auto old = d.template load<S>(ea, false);
    if (d.stopped()) {
        return true;
    }
    d.template store<S>(ea, d.gpr(in.rm), false);
    if (!d.stopped()) {
        d.set_gpr(in.rd, old);
    }
    return true;
}

// --------------------------------------------------------------------------------------------------- branches

// Where a call comes back to, with the instruction set in bit 0.
template <class D>
[[gnu::always_inline]] constexpr void link(D& d, const Insn& in) {
    d.set_gpr(14, d.constant((d.pc() + in.length) | (in.has(flag::kThumb) ? 1u : 0u)));
}
template <unsigned S, class D>
[[gnu::always_inline]] constexpr bool table_branch(D& d, const Insn& in) {
    const auto index = d.gpr(in.rm);
    const auto table = reg(d, in, in.rn);
    const auto entry = d.template load<S>(d.add(table, S == 2 ? d.shift_left(index, d.constant(1)) : index), false);
    if (!d.stopped()) {
        d.jump(in, d.add(d.constant(d.pc() + 4), d.shift_left(entry, d.constant(1))));
    }
    return true;
}

// --------------------------------------------------------------------------------- the extension registers

// D0 to D15 are S0 to S31, two in each.
template <class D>
[[gnu::always_inline]] constexpr auto single(D& d, unsigned n) {
    return d.element(n / 2, 4, n % 2);
}
template <class D>
[[gnu::always_inline]] constexpr void set_single(D& d, unsigned n, const auto& v) {
    d.set_element(n / 2, 4, n % 2, v);
}
template <bool kDouble, class D>
[[gnu::always_inline]] constexpr auto float_register(D& d, unsigned n) {
    if constexpr (kDouble) {
        return d.doubleword(n);
    } else {
        return single(d, n);
    }
}

// Does `statements` unless the extension is off.
template <class D>
[[gnu::always_inline]] constexpr bool extension(D& d, const auto& statements, bool system = false) {
    d.uses_extension(system);
    if (!d.stopped()) {
        statements();
    }
    return true;
}

template <bool kDouble, class D>
struct FloatOperands {
    D& d;
    const Insn& in;
    [[gnu::always_inline]] constexpr auto old() const { return float_register<kDouble>(d, in.rd); }
    [[gnu::always_inline]] constexpr auto n() const { return float_register<kDouble>(d, in.rn); }
    [[gnu::always_inline]] constexpr auto m() const { return float_register<kDouble>(d, in.rm); }
    [[gnu::always_inline]] constexpr auto product() const { return d.float_product(n(), m()); }
};
// Rd = f(the operands), in the instruction's precision
template <class D>
[[gnu::always_inline]] constexpr bool to_float_rd(D& d, const Insn& in, const auto& f) {
    return extension(d, [&] [[gnu::always_inline]] {
        if (in.has(flag::kDouble)) {
            d.set_doubleword(in.rd, f(FloatOperands<true, D>{d, in}));
        } else {
            set_single(d, in.rd, f(FloatOperands<false, D>{d, in}));
        }
    });
}

template <class D>
[[gnu::always_inline]] constexpr bool compare_floats(D& d, const Insn& in) {
    const bool any = in.op == Op::VCmpe;
    const bool with_zero = in.has(flag::kCompareZero);
    return extension(d, [&] [[gnu::always_inline]] {
        if (!in.has(flag::kDouble)) {
            d.compare(single(d, in.rd), with_zero ? d.constant(0) : single(d, in.rm), any);
        } else if (with_zero) {
            d.compare(d.doubleword(in.rd), d.template widened<false>(d.constant(0)), any);
        } else {
            d.compare(d.doubleword(in.rd), d.doubleword(in.rm), any);
        }
    });
}

template <class D>
[[gnu::always_inline]] constexpr void convert_fixed(D& d, const Insn& in) {
    const Fixed as{in.imm2, 8u * in.size, in.has(flag::kUnsigned)};
    if (!in.has(flag::kDouble)) {
        const auto v = single(d, in.rd);
        set_single(d, in.rd,
                   in.has(flag::kToFixed) ? d.to_integer(v, as, true) : d.template from_integer<false>(v, as));
    } else if (!in.has(flag::kToFixed)) {
        d.set_doubleword(in.rd, d.template from_integer<true>(d.low(d.doubleword(in.rd)), as));
    } else {
        const auto v = d.to_integer(d.doubleword(in.rd), as, true);
        d.set_doubleword(in.rd, as.is_unsigned ? d.template widened<false>(v) : d.template widened<true>(v));
    }
}
template <class D>
[[gnu::always_inline]] constexpr void convert_half(D& d, const Insn& in) {
    const auto half_of = [&](unsigned n) { return n % 2 * 2 + (in.has(flag::kTop) ? 1u : 0u); };
    if (in.has(flag::kToHalf)) {
        d.set_element(in.rd / 2u, 2, half_of(in.rd), d.to_half(single(d, in.rm)));
    } else {
        set_single(d, in.rd, d.from_half(d.element(in.rm / 2u, 2, half_of(in.rm))));
    }
}

template <class D>
[[gnu::always_inline]] constexpr void move_two(D& d, const Insn& in) {
    const bool one = in.op == Op::VMovCoreD;  // register of 64 bits
    if (in.has(flag::kToCore)) {
        const auto low = one ? d.element(in.rm, 4, 0) : single(d, in.rm);
        const auto high = one ? d.element(in.rm, 4, 1) : single(d, in.rm + 1u);
        d.set_gpr(in.rd, low);
        d.set_gpr(in.ra, high);
    } else if (one) {
        d.set_doubleword(in.rm, d.joined(d.gpr(in.ra), d.gpr(in.rd)));
    } else {
        set_single(d, in.rm, d.gpr(in.rd));
        set_single(d, in.rm + 1u, d.gpr(in.ra));
    }
}
template <class D>
[[gnu::always_inline]] constexpr auto element_with_sign(D& d, const Insn& in) {
    const auto v = d.element(in.rn, in.size, in.imm);
    return in.has(flag::kUnsigned) || in.size == 4 ? v
           : in.size == 1                          ? d.template extended<1>(v)
                                                   : d.template extended<2>(v);
}

// Registers one after the other, from `ea`. One that faults in the middle has stored what came before, or loaded
// nothing. What is loaded is in `values` until it is all there.
template <bool kLoad, bool kDouble, class D>
[[gnu::always_inline]] constexpr void transfer(D& d, const Insn& in, const auto& ea, unsigned count) {
    std::array<decltype(float_register<kDouble>(d, 0)), kDouble ? 16 : 32> values{};
    for (unsigned k = 0; k < count; ++k) {
        const auto at = d.step(ea, k * (kDouble ? 8 : 4));
        if constexpr (kLoad && kDouble) {
            values[k] = d.load_elements(at, 4);
        } else if constexpr (kLoad) {
            values[k] = d.template load<4>(at, false);
        } else if constexpr (kDouble) {
            d.store_elements(at, 4, d.doubleword(in.rd + k));
        } else {
            d.template store<4>(at, single(d, in.rd + k), false);
        }
        if (d.stopped()) {
            return;
        }
    }
    if constexpr (kLoad) {
        for (unsigned k = 0; k < count; ++k) {
            if constexpr (kDouble) {
                d.set_doubleword(in.rd + k, values[k]);
            } else {
                set_single(d, in.rd + k, values[k]);
            }
        }
    }
}
template <bool kLoad, class D>
[[gnu::always_inline]] constexpr bool extension_transfer(D& d, const Insn& in) {
    const bool one = in.op == Op::VLdr || in.op == Op::VStr;
    return extension(d, [&] [[gnu::always_inline]] {
        const auto base = reg(d, in, in.rn);
        const auto moved = d.step(base, in.has(flag::kU) ? in.imm : 0u - in.imm);
        const auto first = one || in.has(flag::kP) ? moved : base;
        d.must_align(first, 4, !kLoad);
        if (d.stopped()) {
            return;
        }
        const unsigned count = one ? 1 : in.reglist;
        if (in.has(flag::kDouble)) {
            transfer<kLoad, true>(d, in, first, count);
        } else {
            transfer<kLoad, false>(d, in, first, count);
        }
        if (!d.stopped() && in.has(flag::kW)) {
            d.set_gpr(in.rn, moved);
        }
    });
}

template <class D>
[[gnu::always_inline]] constexpr auto whole_result(D& d, NeonOp op, const auto& old, const auto& n, const auto& m) {
    const auto mixed = [&](const auto& mask, const auto& a, const auto& b) {
        const auto first = d.long_both(a, mask);
        return d.long_either(first, d.long_both(b, d.long_complement(mask)));
    };
    if (op == NeonOp::Vadd) return d.long_sum(n, m);
    if (op == NeonOp::Vsub) return d.long_difference(n, m);
    if (op == NeonOp::Vand) return d.long_both(n, m);
    if (op == NeonOp::Vbic) return d.long_both(n, d.long_complement(m));
    if (op == NeonOp::Vorr) return d.long_either(n, m);
    if (op == NeonOp::Vorn) return d.long_either(n, d.long_complement(m));
    if (op == NeonOp::Veor) return d.long_one(n, m);
    if (op == NeonOp::Vbsl) return mixed(old, n, m);
    if (op == NeonOp::Vbit) return mixed(m, n, old);
    if (op == NeonOp::Vbif) return mixed(m, old, n);
    return d.long_complement(m);  // Vmvn
}
template <class D>
[[gnu::always_inline]] constexpr void whole(D& d, const Insn& in) {
    const auto op = NeonOp(in.sub);
    for (unsigned k = 0; k < (in.has(flag::kQuad) ? 2u : 1u); ++k) {
        const auto m = d.doubleword(in.rm + k);
        const auto old = d.doubleword(in.rd + k);
        if (op == NeonOp::Vswp) {
            d.set_doubleword(in.rd + k, m);
            d.set_doubleword(in.rm + k, old);
        } else if (op == NeonOp::Vorr && in.rn == in.rm) {
            d.set_doubleword(in.rd + k, m);  // VMOV
        } else {
            d.set_doubleword(in.rd + k, whole_result(d, op, old, d.doubleword(in.rn + k), m));
        }
    }
}
template <class D>
[[gnu::always_inline]] constexpr void with_immediate(D& d, const Insn& in) {
    const auto op = NeonOp(in.sub);
    const bool inverted = op == NeonOp::VmvnI || op == NeonOp::VbicI;
    const auto v = d.joined(d.constant(inverted ? ~in.imm2 : in.imm2), d.constant(inverted ? ~in.imm : in.imm));
    for (unsigned k = 0; k < (in.has(flag::kQuad) ? 2u : 1u); ++k) {
        d.set_doubleword(in.rd + k, op == NeonOp::VorrI   ? d.long_either(d.doubleword(in.rd + k), v)
                                    : op == NeonOp::VbicI ? d.long_both(d.doubleword(in.rd + k), v)
                                                          : v);
    }
}
template <class D>
[[gnu::always_inline]] constexpr void repeat(D& d, const Insn& in) {
    const bool from_core = NeonOp(in.sub) == NeonOp::VdupCore;  // (which has the destination in rn)
    const auto v = d.repeated(from_core ? d.gpr(in.rd) : d.element(in.rm & 31, in.size, in.imm), in.size);
    for (unsigned k = 0; k < (in.has(flag::kQuad) ? 2u : 1u); ++k) {
        d.set_doubleword((from_core ? in.rn : in.rd) + k, v);
    }
}

template <class D>
[[gnu::always_inline]] constexpr auto load_sized(D& d, unsigned size, const auto& ea) {
    return size == 1 ? d.template load<1>(ea, false)
           : size == 2 ? d.template load<2>(ea, false) : d.template load<4>(ea, false);
}
template <class D>
[[gnu::always_inline]] constexpr void store_sized(D& d, unsigned size, const auto& ea, const auto& v) {
    switch (size) {
        case 1: d.template store<1>(ea, v, false); return;
        case 2: d.template store<2>(ea, v, false); return;
        default: d.template store<4>(ea, v, false); return;
    }
}
// VLD1 and VST1 of whole registers; and of VLD1 to VLD4 and VST1 to VST4 those of one element for each register, or for
// all the elements of each.
template <class D>
[[gnu::always_inline]] constexpr bool elements_transfer(D& d, const Insn& in) {
    const bool loads = NeonOp(in.sub) == NeonOp::Vld;
    const bool registers = in.op == Op::NeonLdStMulti;
    const unsigned members = in.imm & 0xF;
    const unsigned count = in.imm >> 4 & 0xF;
    const unsigned apart = in.imm >> 8 & 0xF;
    const unsigned index = in.imm >> 12 & 0xF;
    const unsigned transfers = registers ? count : members;
    const unsigned bytes = registers ? 8 : in.size;
    const auto place = [&](unsigned k) { return (in.rd + k * (registers ? 1 : apart)) & 31; };
    return extension(d, [&] [[gnu::always_inline]] {
        const auto base = d.gpr(in.rn);
        if (const uint32_t alignment = in.imm >> 16; alignment != 0) {
            d.must_align(base, alignment, !loads);
            if (d.stopped()) {
                return;
            }
        }
        std::array<decltype(d.doubleword(0)), 4> whole{};
        std::array<decltype(d.gpr(0)), 4> parts{};
        // (two that are a Q register are that where it makes a difference: to a reader)
        const auto pair = [&](unsigned k) { return registers && k + 1 < transfers && (place(k) & 1) == 0; };
        for (unsigned k = 0; k < transfers; ++k) {
            const auto at = d.step(base, k * bytes);
            if constexpr (requires { d.load_quadword(at); }) {
                if (pair(k)) {
                    if (loads) {
                        whole[k] = d.load_quadword(at);
                    } else {
                        d.store_quadword(at, place(k));
                    }
                    ++k;
                    continue;
                }
            }
            if (registers && loads) {
                whole[k] = d.load_elements(at, in.size);
            } else if (registers) {
                d.store_elements(at, in.size, d.doubleword(place(k)));
            } else if (loads) {
                parts[k] = load_sized(d, in.size, at);
            } else {
                store_sized(d, in.size, at, d.element(place(k), in.size, index));
            }
            if (d.stopped()) {
                return;
            }
        }
        for (unsigned k = 0; loads && k < transfers; ++k) {
            if constexpr (requires { d.set_quadword(place(k), whole[k]); }) {
                if (pair(k)) {
                    d.set_quadword(place(k), whole[k]);
                    ++k;
                    continue;
                }
            }
            if (registers) {
                d.set_doubleword(place(k), whole[k]);
            } else if (in.op == Op::NeonLdStLane) {
                d.set_element(place(k), in.size, index, parts[k]);
            } else {
                const auto all = d.repeated(parts[k], in.size);
                for (unsigned r = 0; r < count; ++r) {
                    d.set_doubleword((place(k) + r) & 31, all);
                }
            }
        }
        if (in.rm != 15) {
            d.set_gpr(in.rn, in.rm == 13 ? d.step(base, transfers * bytes) : d.add(base, d.gpr(in.rm)));
        }
    });
}

}  // namespace semantics

// For an instruction has_shared_semantics() names; false for any other, and nothing is done. One that faults is
// stopped() after it, and the domain has done with it what there is to do.
template <class D>
[[gnu::always_inline]] constexpr bool perform(D& d, const Insn& in) {
    using namespace semantics;
    const auto n = [&] [[gnu::always_inline]] { return d.gpr(in.rn); };
    const auto m = [&] [[gnu::always_inline]] { return d.gpr(in.rm); };
    const auto a = [&] [[gnu::always_inline]] { return reg(d, in, in.rn); };
    const auto rd = [&] [[gnu::always_inline]] (const auto& v) { return to_rd(d, in, v); };
    const bool thumb = in.has(flag::kThumb);
    switch (in.op) {
        case Op::And: {
            const auto o = operand2(d, in);
            return logical(d, in, d.both_bits(a(), o.value), o);
        }
        case Op::Eor: {
            const auto o = operand2(d, in);
            return logical(d, in, d.one_bit(a(), o.value), o);
        }
        case Op::Orr: {
            const auto o = operand2(d, in);
            return logical(d, in, d.either_bit(a(), o.value), o);
        }
        case Op::Orn: {
            const auto o = operand2(d, in);
            return logical(d, in, d.either_bit(a(), d.complement(o.value)), o);
        }
        case Op::Bic: {
            const auto o = operand2(d, in);
            return logical(d, in, d.both_bits(a(), d.complement(o.value)), o);
        }
        case Op::Mov: {
            const auto o = operand2(d, in);
            return logical(d, in, o.value, o);
        }
        case Op::Mvn: {
            const auto o = operand2(d, in);
            return logical(d, in, d.complement(o.value), o);
        }
        case Op::Tst: {
            const auto o = operand2(d, in);
            logical_flags(d, in, d.both_bits(a(), o.value), o);
            return true;
        }
        case Op::Teq: {
            const auto o = operand2(d, in);
            logical_flags(d, in, d.one_bit(a(), o.value), o);
            return true;
        }
        case Op::Add: {
            const auto b = operand2(d, in).value;
            const auto x = a();
            const auto r = d.add(x, b);
            return result(d, in, r, [&] [[gnu::always_inline]] { sum_flags(d, x, b, r); });
        }
        case Op::Cmn: {
            const auto b = operand2(d, in).value;
            const auto x = a();
            sum_flags(d, x, b, d.add(x, b));
            return true;
        }
        case Op::Adc: {
            const auto b = operand2(d, in).value;
            const auto x = a();
            const auto r = d.add(x, b, d.carry());
            return result(d, in, r.value, [&] [[gnu::always_inline]] {
                d.set_nz(r.value);
                d.set_carry(r.carry);
                d.set_overflow(d.sum_overflows(x, b, r.value));
            });
        }
        case Op::Sub: {
            const auto b = operand2(d, in).value;
            return subtract(d, in, a(), b);
        }
        case Op::Rsb: {
            const auto b = operand2(d, in).value;
            return subtract(d, in, b, a());
        }
        case Op::Cmp: {
            const auto b = operand2(d, in).value;
            const auto x = a();
            difference_flags(d, x, b, d.subtract(x, b));
            return true;
        }
        case Op::Sbc: {
            const auto b = operand2(d, in).value;
            return subtract_with_carry(d, in, a(), b);
        }
        case Op::Rsc: {
            const auto b = operand2(d, in).value;
            return subtract_with_carry(d, in, b, a());
        }
        case Op::Movw: return rd(d.constant(in.imm));
        case Op::Movt:
            return rd(d.either_bit(d.both_bits(d.gpr(in.rd), d.constant(0xFFFF)), d.constant(in.imm << 16)));

        case Op::Mul: return product_to_rd(d, in, d.multiply(n(), m()));
        case Op::Mla: return product_to_rd(d, in, d.add(d.multiply(n(), m()), d.gpr(in.ra)));
        case Op::Mls: return rd(d.subtract(d.gpr(in.ra), d.multiply(n(), m())));
        case Op::Umull: return long_result(d, in, d.template product<false>(n(), m()));
        case Op::Smull: return long_result(d, in, d.template product<true>(n(), m()));
        case Op::Umlal: return long_result(d, in, d.long_sum(d.template product<false>(n(), m()), accumulator(d, in)));
        case Op::Smlal: return long_result(d, in, d.long_sum(d.template product<true>(n(), m()), accumulator(d, in)));
        case Op::Umaal: {
            const auto r = d.long_sum(d.template product<false>(n(), m()), d.template widened<false>(d.gpr(in.ra)));
            return long_result(d, in, d.long_sum(r, d.template widened<false>(d.gpr(in.rd))));
        }
        case Op::Smulxy: return rd(half_product(d, in));
        case Op::Smlaxy: return accumulate_noting(d, in, half_product(d, in));
        case Op::Smulwy: return rd(d.middle(d.template product<true>(n(), half(d, m(), (in.sub & 2) != 0))));
        case Op::Smlawy:
            return accumulate_noting(d, in, d.middle(d.template product<true>(n(), half(d, m(), (in.sub & 2) != 0))));
        case Op::Smlalxy:
            return long_result(d, in, d.long_sum(d.template widened<true>(half_product(d, in)), accumulator(d, in)));
        case Op::Smuad: return noting_overflow(d, in, dual(d, in, false));
        case Op::Smusd: return noting_overflow(d, in, dual(d, in, true));
        case Op::Smlad:
            return noting_overflow(d, in, d.long_sum(dual(d, in, false), d.template widened<true>(d.gpr(in.ra))));
        case Op::Smlsd:
            return noting_overflow(d, in, d.long_sum(dual(d, in, true), d.template widened<true>(d.gpr(in.ra))));
        case Op::Smlald: return long_result(d, in, d.long_sum(dual(d, in, false), accumulator(d, in)));
        case Op::Smlsld: return long_result(d, in, d.long_sum(dual(d, in, true), accumulator(d, in)));
        case Op::Smmul: return most_significant(d, in, d.template product<true>(n(), m()));
        case Op::Smmla:
            return most_significant(d, in, d.long_sum(d.joined(d.gpr(in.ra), d.constant(0)),
                                                      d.template product<true>(n(), m())));
        case Op::Smmls:
            return most_significant(d, in, d.long_difference(d.joined(d.gpr(in.ra), d.constant(0)),
                                                             d.template product<true>(n(), m())));

        case Op::Qadd: return saturating<true>(d, in, m(), n());
        case Op::Qsub: return saturating<false>(d, in, m(), n());
        case Op::Qdadd: return saturating<true>(d, in, m(), doubled(d, n()));
        case Op::Qdsub: return saturating<false>(d, in, m(), doubled(d, n()));
        case Op::Ssat: return saturate<true>(d, in);
        case Op::Usat: return saturate<false>(d, in);
        case Op::Ssat16: return saturate_halves<true>(d, in);
        case Op::Usat16: return saturate_halves<false>(d, in);
        case Op::Parallel: return in.sub < 18 ? parallel<true>(d, in) : parallel<false>(d, in);

        case Op::Clz: return rd(d.leading_zeros(m()));
        case Op::Rev: return rd(d.bytes_reversed(m()));
        case Op::Rev16: return rd(d.rotate_right(d.bytes_reversed(m()), d.constant(16)));
        case Op::Revsh: return rd(d.shift_algebraic(d.bytes_reversed(m()), d.constant(16)));
        case Op::Rbit: return rd(d.bits_reversed(m()));
        case Op::Sel: return select_bytes(d, in);
        case Op::Usad8: return rd(byte_differences(d, in));
        case Op::Usada8: return rd(d.add(byte_differences(d, in), d.gpr(in.ra)));
        case Op::Pkhbt: case Op::Pkhtb: {
            const uint32_t from_m = in.op == Op::Pkhbt ? 0xFFFF0000 : 0xFFFF;
            const auto part = d.both_bits(shifted_rm(d, in, m()), d.constant(from_m));
            return rd(d.either_bit(d.both_bits(n(), d.constant(~from_m)), part));
        }
        case Op::Sxtb: return extended_and_added(d, in, d.template extended<1>(rotated_rm(d, in)));
        case Op::Sxth: return extended_and_added(d, in, d.template extended<2>(rotated_rm(d, in)));
        case Op::Uxtb: return extended_and_added(d, in, d.both_bits(rotated_rm(d, in), d.constant(0xFF)));
        case Op::Uxth: return extended_and_added(d, in, d.both_bits(rotated_rm(d, in), d.constant(0xFFFF)));
        case Op::Sxtb16: {
            const auto r = rotated_rm(d, in);
            const auto low = d.template extended<1>(r);
            return halves_added(d, in, low, d.template extended<1>(d.shift_right(r, d.constant(16))));
        }
        case Op::Uxtb16: {
            const auto r = rotated_rm(d, in);
            const auto low = d.both_bits(r, d.constant(0xFF));
            return halves_added(d, in, low, d.both_bits(d.shift_right(r, d.constant(16)), d.constant(0xFF)));
        }
        case Op::Bfc: return rd(d.both_bits(d.gpr(in.rd), d.constant(~(low_bits(in.imm2 >> 8) << (in.imm2 & 0xFF)))));
        case Op::Bfi: {
            const uint32_t from = in.imm2 & 0xFF;
            const uint32_t mask = low_bits(in.imm2 >> 8) << from;
            const auto moved = from == 0 ? n() : d.shift_left(n(), d.constant(from));
            const auto kept = d.both_bits(d.gpr(in.rd), d.constant(~mask));
            return rd(d.either_bit(kept, d.both_bits(moved, d.constant(mask))));
        }
        case Op::Sbfx: return field<true>(d, in);
        case Op::Ubfx: return field<false>(d, in);

        case Op::Bl: link(d, in); [[fallthrough]];
        case Op::B: d.jump(in, d.constant(pc_read(d.pc(), thumb) + in.imm)); return true;
        case Op::BlxImm: {  // to the other instruction set
            link(d, in);
            const uint32_t from = pc_read(d.pc(), thumb) & ~3u;
            d.exchange(in, d.constant((from + in.imm) | (thumb ? 0u : 1u)));
            return true;
        }
        case Op::Bx: d.exchange(in, reg(d, in, in.rm)); return true;
        case Op::BlxReg: {
            const auto to = reg(d, in, in.rm);
            link(d, in);
            d.exchange(in, to);
            return true;
        }
        case Op::Cbz: case Op::Cbnz:
            d.jump_if(d.is(d.zero(n()), in.op == Op::Cbz), pc_read(d.pc(), true) + in.imm);
            return true;
        case Op::Tbb: return table_branch<1>(d, in);
        case Op::Tbh: return table_branch<2>(d, in);

        case Op::Ldr: return load<4, false>(d, in);
        case Op::Ldrb: return load<1, false>(d, in);
        case Op::Ldrh: return load<2, false>(d, in);
        case Op::Ldrsb: return load<1, true>(d, in);
        case Op::Ldrsh: return load<2, true>(d, in);
        case Op::Str: return store<4>(d, in);
        case Op::Strb: return store<1>(d, in);
        case Op::Strh: return store<2>(d, in);
        case Op::Ldrd: return load_two(d, in);
        case Op::Strd: return store_two(d, in);
        case Op::Ldm: return !in.has(flag::kUser | flag::kReturn) && multiple<true>(d, in);
        case Op::Stm: return !in.has(flag::kUser | flag::kReturn) && multiple<false>(d, in);
        case Op::Ldrex: return load_exclusive<4>(d, in);
        case Op::Ldrexb: return load_exclusive<1>(d, in);
        case Op::Ldrexh: return load_exclusive<2>(d, in);
        case Op::Ldrexd: return load_exclusive<8>(d, in);
        case Op::Strex: return store_exclusive<4>(d, in);
        case Op::Strexb: return store_exclusive<1>(d, in);
        case Op::Strexh: return store_exclusive<2>(d, in);
        case Op::Strexd: return store_exclusive<8>(d, in);
        case Op::Swp: return swap<4>(d, in);
        case Op::Swpb: return swap<1>(d, in);
        case Op::Pld: case Op::Pli: case Op::Nop: case Op::Dmb: case Op::Dsb: case Op::Isb: return true;

        case Op::VMla: return to_float_rd(d, in, [&](const auto& r) { return d.float_sum(r.old(), r.product()); });
        case Op::VMls:
            return to_float_rd(d, in, [&](const auto& r) {
                return d.float_sum(r.old(), d.float_negative(r.product()));
            });
        case Op::VNmla:
            return to_float_rd(d, in, [&](const auto& r) {
                return d.float_sum(d.float_negative(r.old()), d.float_negative(r.product()));
            });
        case Op::VNmls:
            return to_float_rd(d, in, [&](const auto& r) {
                return d.float_sum(d.float_negative(r.old()), r.product());
            });
        case Op::VNmul: return to_float_rd(d, in, [&](const auto& r) { return d.float_negative(r.product()); });
        case Op::VMul: return to_float_rd(d, in, [&](const auto& r) { return r.product(); });
        case Op::VAdd: return to_float_rd(d, in, [&](const auto& r) { return d.float_sum(r.n(), r.m()); });
        case Op::VSub: return to_float_rd(d, in, [&](const auto& r) { return d.float_difference(r.n(), r.m()); });
        case Op::VDiv: return to_float_rd(d, in, [&](const auto& r) { return d.float_quotient(r.n(), r.m()); });
        case Op::VMovReg: return to_float_rd(d, in, [&](const auto& r) { return r.m(); });
        case Op::VAbs: return to_float_rd(d, in, [&](const auto& r) { return d.float_magnitude(r.m()); });
        case Op::VNeg: return to_float_rd(d, in, [&](const auto& r) { return d.float_negative(r.m()); });
        case Op::VSqrt: return to_float_rd(d, in, [&](const auto& r) { return d.float_root(r.m()); });
        case Op::VMovImm:
            return extension(d, [&] [[gnu::always_inline]] {
                if (in.has(flag::kDouble)) {
                    d.set_doubleword(in.rd, d.joined(d.constant(in.imm), d.constant(in.imm2)));
                } else {
                    set_single(d, in.rd, d.constant(in.imm2));
                }
            });
        case Op::VCmp: case Op::VCmpe: return compare_floats(d, in);
        case Op::VCvtFF:
            return extension(d, [&] [[gnu::always_inline]] {
                if (in.has(flag::kDouble)) {
                    set_single(d, in.rd, d.to_single(d.doubleword(in.rm)));
                } else {
                    d.set_doubleword(in.rd, d.to_double(single(d, in.rm)));
                }
            });
        case Op::VCvtToFloat:
            return extension(d, [&] [[gnu::always_inline]] {
                const Fixed as{.is_unsigned = in.has(flag::kUnsigned)};
                if (in.has(flag::kDouble)) {
                    d.set_doubleword(in.rd, d.template from_integer<true>(single(d, in.rm), as));
                } else {
                    set_single(d, in.rd, d.template from_integer<false>(single(d, in.rm), as));
                }
            });
        case Op::VCvtToInt:
            return extension(d, [&] [[gnu::always_inline]] {
                const Fixed as{.is_unsigned = in.has(flag::kUnsigned)};
                const bool truncates = in.has(flag::kRoundZero);
                set_single(d, in.rd, in.has(flag::kDouble) ? d.to_integer(d.doubleword(in.rm), as, truncates)
                                                           : d.to_integer(single(d, in.rm), as, truncates));
            });
        case Op::VCvtFixed: return extension(d, [&] [[gnu::always_inline]] { convert_fixed(d, in); });
        case Op::VCvtHalf: return extension(d, [&] [[gnu::always_inline]] { convert_half(d, in); });

        case Op::VLdr: case Op::VLdm: return extension_transfer<true>(d, in);
        case Op::VStr: case Op::VStm: return extension_transfer<false>(d, in);
        case Op::VMovCoreS:
            return extension(d, [&] [[gnu::always_inline]] {
                if (in.has(flag::kToCore)) {
                    d.set_gpr(in.rd, single(d, in.rn));
                } else {
                    set_single(d, in.rn, d.gpr(in.rd));
                }
            });
        case Op::VMovCoreD: case Op::VMovCore2S: return extension(d, [&] [[gnu::always_inline]] { move_two(d, in); });
        case Op::VMovCoreScalar:
            return extension(d, [&] [[gnu::always_inline]] { d.set_element(in.rn, in.size, in.imm, d.gpr(in.rd)); });
        case Op::VMovScalarCore:
            return extension(d, [&] [[gnu::always_inline]] { d.set_gpr(in.rd, element_with_sign(d, in)); });
        case Op::VMrs: {
            const auto read = [&] [[gnu::always_inline]] {
                if (in.rd == 15) {
                    d.take_comparison();
                } else {
                    d.set_gpr(in.rd, d.extension_register(in.imm));
                }
            };
            return has_shared_semantics(in) && extension(d, read, in.imm != 1);
        }
        case Op::VMsr: {
            const auto write = [&] [[gnu::always_inline]] { d.set_extension_register(in.imm, d.gpr(in.rd)); };
            return has_shared_semantics(in) && extension(d, write, in.imm != 1);
        }

        case Op::NeonThreeSame: case Op::NeonMisc:
            return is_whole(in) && extension(d, [&] [[gnu::always_inline]] { whole(d, in); });
        case Op::NeonImm: return extension(d, [&] [[gnu::always_inline]] { with_immediate(d, in); });
        case Op::NeonDup: return extension(d, [&] [[gnu::always_inline]] { repeat(d, in); });
        case Op::NeonLdStMulti: return has_shared_semantics(in) && elements_transfer(d, in);
        case Op::NeonLdStLane: case Op::NeonLdStAll: return elements_transfer(d, in);

        case Op::Undefined: case Op::It: case Op::Clrex: case Op::Mrs: case Op::Msr: case Op::Cps: case Op::Srs:
        case Op::Rfe: case Op::Setend: case Op::Svc: case Op::Bkpt: case Op::Smc: case Op::Yield: case Op::Wfe:
        case Op::Wfi: case Op::Sev: case Op::Mcr: case Op::Mrc: case Op::Mcrr: case Op::Mrrc: case Op::NeonThreeDiff:
        case Op::NeonScalar: case Op::NeonShift: case Op::NeonExt: case Op::NeonTbl: case Op::Count_:
            break;
    }
    return false;
}

}  // namespace sim::armv7
