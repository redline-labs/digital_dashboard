// What instructions do, written once.
//
// perform() runs an instruction over a Domain, which decides what a value is: a number in the interpreter (interp.h), a
// node of the JIT's intermediate form (jit/build_ir.cpp), a P-code varnode for the decompiler (lift.h). The order of
// the statements is part of the meaning: a load reads, moves the pointer, then writes the register, so what the manual
// leaves undefined (LD r30, Z+) is at least the same everywhere here.
//
// Values are 8 or 16 bits; where an operation needs to be told, S is the size in bytes. A domain has
//
//   reg(r), set_reg(r, v)       a register; pair(r), set_pair(r, w): two, the low one at r;
//                               copy_pair(to, from)
//   constant<S>(number)
//   add<S>(a, b), subtract<S>(a, b)              Sum
//   add<S>(a, b, carry), subtract<S>(a, b, carry)
//   compare(a, b), compare(a, b, carry)          a subtraction nobody wants the value of
//   both_bits, either_bit, one_bit(a, b)         and, or, xor
//   complement(a), swapped(a), step(w, number)
//   shifted<op>(a)              right by one; ROR takes the carry in
//   multiply(a_signed, b_signed, a, b)           16 bits; doubled(w)
//   with_t(a, n)                a with bit n replaced by T; set_t(a, n): T from bit n
//   zero<S>(v), sign<S>(v), bit<S>(v, n), equal(a, b), known(bool)     flags
//   still_zero(v)               v is zero, and Z was set
//   shift_overflow(v, a)        sign(v) differs from bit 0 of a
//   c(), status(n)              a flag of SREG as it is
//   set_flags<mask>(Status)     those of SREG that the mask names
//   set_status(n, on)           BSET, BCLR: I holds interrupts off for one more instruction
//   load(w, number), store(w, number, v)         the data space, at a pointer and a displacement
//   load_at(number), store_at(number, v)         the same at an address in the instruction
//   write_bit(address, n, on)   SBI, CBI: that bit alone
//   load_flash(w)               the byte at a byte address
//   push(v), pop()
//   branch(in, flag, when), skip(in, flag, when) go if the flag is `when`
//   jump(in), jump_indirect(w), call(in), call_indirect(w), return_()
//
// What is not here is not about values: RETI, SLEEP, SPM, WDR and BREAK are each engine's own.
#pragma once

#include <cstdint>

#include "avr/isa.h"

namespace sim::avr {

template <class Value, class Flag>
struct Sum {
    Value value;
    Flag carry;
    Flag half;
    Flag overflow;
    Flag less;  // the sign of the true result, which is N ^ V
};

template <class Flag>
struct Status {
    Flag h, s, v, n, z, c;
};

// Whether perform() has the operation.
constexpr bool has_shared_semantics(Op op) {
    switch (op) {
        case Op::Nop: case Op::Movw: case Op::Muls: case Op::Mulsu: case Op::Fmul: case Op::Fmuls: case Op::Fmulsu:
        case Op::Mul: case Op::Cpc: case Op::Sbc: case Op::Add: case Op::Cpse: case Op::Cp: case Op::Sub: case Op::Adc:
        case Op::And: case Op::Eor: case Op::Or: case Op::Mov: case Op::Cpi: case Op::Sbci: case Op::Subi:
        case Op::Ori: case Op::Andi: case Op::Ldi: case Op::Adiw: case Op::Sbiw: case Op::Com: case Op::Neg:
        case Op::Swap: case Op::Inc: case Op::Asr: case Op::Lsr: case Op::Ror: case Op::Dec: case Op::Bld:
        case Op::Bst: case Op::Ldd: case Op::Std: case Op::LdX: case Op::LdInc: case Op::LdDec: case Op::StX:
        case Op::StInc: case Op::StDec: case Op::Lds: case Op::Sts: case Op::Push: case Op::Pop: case Op::Lpm:
        case Op::LpmInc: case Op::In: case Op::Out: case Op::Sbi: case Op::Cbi: case Op::Sbic: case Op::Sbis:
        case Op::Rjmp: case Op::Rcall: case Op::Jmp: case Op::Call: case Op::Ijmp: case Op::Icall: case Op::Ret:
        case Op::Brbs: case Op::Brbc: case Op::Sbrc: case Op::Sbrs: case Op::Bset: case Op::Bclr:
            return true;
        case Op::Illegal: case Op::Spm: case Op::Reti: case Op::Sleep: case Op::Break: case Op::Wdr:
            return false;
    }
    return false;
}

namespace semantics {

inline constexpr uint8_t kLogic = sreg::kS | sreg::kV | sreg::kN | sreg::kZ;

// The operation is a template argument so that an engine that has just switched on it does not test it again.
template <Op kOp, class D>
[[gnu::always_inline]] constexpr void arithmetic(D& d, const Insn& in, const auto& a, const auto& b) {
    constexpr bool kAdds = kOp == Op::Add || kOp == Op::Adc;
    constexpr bool kCompares = kOp == Op::Cp || kOp == Op::Cpc || kOp == Op::Cpi;
    constexpr bool kCarries = kOp == Op::Adc || kOp == Op::Sbc || kOp == Op::Sbci || kOp == Op::Cpc;
    const auto r = [&] {
        if constexpr (kAdds) {
            return kCarries ? d.template add<1>(a, b, d.c()) : d.template add<1>(a, b);
        } else if constexpr (kCompares) {
            return kCarries ? d.compare(a, b, d.c()) : d.compare(a, b);
        } else {
            return kCarries ? d.template subtract<1>(a, b, d.c()) : d.template subtract<1>(a, b);
        }
    }();
    // after a borrow, Z tells whether all of a long result is zero; after ADC it does not
    const auto z = kCarries && !kAdds ? d.still_zero(r.value) : d.template zero<1>(r.value);
    d.template set_flags<sreg::kArithmetic>({r.half, r.less, r.overflow, d.template sign<1>(r.value), z, r.carry});
    if constexpr (!kCompares) {
        d.set_reg(in.rd, r.value);
    }
}

template <Op kOp, class D>
[[gnu::always_inline]] constexpr void logic(D& d, const Insn& in, const auto& a, const auto& b) {
    const auto r = kOp == Op::And ? d.both_bits(a, b) : kOp == Op::Or ? d.either_bit(a, b) : d.one_bit(a, b);
    const auto n = d.template sign<1>(r);
    d.template set_flags<kLogic>({d.known(false), n, d.known(false), n, d.template zero<1>(r), d.known(false)});
    d.set_reg(in.rd, r);
}

// INC and DEC leave the carry alone: they count in loops of long arithmetic.
template <Op kOp, class D>
[[gnu::always_inline]] constexpr void count(D& d, const Insn& in) {
    const auto a = d.reg(in.rd);
    const auto one = d.template constant<1>(1);
    const auto r = kOp == Op::Inc ? d.template add<1>(a, one) : d.template subtract<1>(a, one);
    d.template set_flags<kLogic>({d.known(false), r.less, r.overflow, d.template sign<1>(r.value),
                                  d.template zero<1>(r.value), d.known(false)});
    d.set_reg(in.rd, r.value);
}

template <Op kOp, class D>
[[gnu::always_inline]] constexpr void word_arithmetic(D& d, const Insn& in) {
    const auto a = d.pair(in.rd);
    const auto k = d.template constant<2>(in.k);
    const auto r = kOp == Op::Adiw ? d.template add<2>(a, k) : d.template subtract<2>(a, k);
    d.template set_flags<kLogic | sreg::kC>({d.known(false), r.less, r.overflow, d.template sign<2>(r.value),
                                             d.template zero<2>(r.value), r.carry});
    d.set_pair(in.rd, r.value);
}

template <class D>
[[gnu::always_inline]] constexpr void complement(D& d, const Insn& in) {
    const auto r = d.complement(d.reg(in.rd));
    const auto n = d.template sign<1>(r);
    d.template set_flags<kLogic | sreg::kC>({d.known(false), n, d.known(false), n, d.template zero<1>(r), d.known(true)});
    d.set_reg(in.rd, r);
}

// V = N ^ C, so S, which is N ^ V, is C.
template <Op kOp, class D>
[[gnu::always_inline]] constexpr void shift(D& d, const Insn& in) {
    const auto a = d.reg(in.rd);
    const auto r = d.template shifted<kOp>(a);
    const auto out = d.template bit<1>(a, 0);
    const auto n = kOp == Op::Lsr ? d.known(false) : d.template sign<1>(r);
    const auto v = kOp == Op::Lsr ? out : d.shift_overflow(r, a);
    d.template set_flags<kLogic | sreg::kC>({d.known(false), out, v, n, d.template zero<1>(r), out});
    d.set_reg(in.rd, r);
}

template <bool kSignedA, bool kSignedB, bool kFractional, class D>
[[gnu::always_inline]] constexpr void multiply(D& d, const Insn& in) {
    const auto a = d.reg(in.rd);
    const auto b = d.reg(in.rr);
    const auto p = d.multiply(kSignedA, kSignedB, a, b);
    const auto r = kFractional ? d.doubled(p) : p;
    d.set_pair(0, r);
    d.template set_flags<sreg::kC | sreg::kZ>({d.known(false), d.known(false), d.known(false), d.known(false),
                                               d.template zero<2>(r), d.template bit<2>(p, 15)});
}

}  // namespace semantics

// For an operation has_shared_semantics() names; false for any other, and nothing is done.
template <class D>
[[gnu::always_inline]] constexpr bool perform(D& d, const Insn& in) {
    using namespace semantics;
    const auto registers = [&]<Op kOp>() { arithmetic<kOp>(d, in, d.reg(in.rd), d.reg(in.rr)); };
    const auto immediate = [&]<Op kOp>() { arithmetic<kOp>(d, in, d.reg(in.rd), d.template constant<1>(in.k)); };
    switch (in.op) {
        case Op::Nop: return true;

        case Op::Movw: d.copy_pair(in.rd, in.rr); return true;
        case Op::Mov: d.set_reg(in.rd, d.reg(in.rr)); return true;
        case Op::Ldi: d.set_reg(in.rd, d.template constant<1>(in.k)); return true;
        case Op::Add: registers.template operator()<Op::Add>(); return true;
        case Op::Adc: registers.template operator()<Op::Adc>(); return true;
        case Op::Sub: registers.template operator()<Op::Sub>(); return true;
        case Op::Sbc: registers.template operator()<Op::Sbc>(); return true;
        case Op::Cp: registers.template operator()<Op::Cp>(); return true;
        case Op::Cpc: registers.template operator()<Op::Cpc>(); return true;
        case Op::Subi: immediate.template operator()<Op::Subi>(); return true;
        case Op::Sbci: immediate.template operator()<Op::Sbci>(); return true;
        case Op::Cpi: immediate.template operator()<Op::Cpi>(); return true;
        case Op::Neg: arithmetic<Op::Sub>(d, in, d.template constant<1>(0), d.reg(in.rd)); return true;
        case Op::And: logic<Op::And>(d, in, d.reg(in.rd), d.reg(in.rr)); return true;
        case Op::Or: logic<Op::Or>(d, in, d.reg(in.rd), d.reg(in.rr)); return true;
        case Op::Eor: logic<Op::Eor>(d, in, d.reg(in.rd), d.reg(in.rr)); return true;
        case Op::Andi: logic<Op::And>(d, in, d.reg(in.rd), d.template constant<1>(in.k)); return true;
        case Op::Ori: logic<Op::Or>(d, in, d.reg(in.rd), d.template constant<1>(in.k)); return true;
        case Op::Com: complement(d, in); return true;
        case Op::Inc: count<Op::Inc>(d, in); return true;
        case Op::Dec: count<Op::Dec>(d, in); return true;
        case Op::Adiw: word_arithmetic<Op::Adiw>(d, in); return true;
        case Op::Sbiw: word_arithmetic<Op::Sbiw>(d, in); return true;
        case Op::Swap: d.set_reg(in.rd, d.swapped(d.reg(in.rd))); return true;
        case Op::Asr: shift<Op::Asr>(d, in); return true;
        case Op::Lsr: shift<Op::Lsr>(d, in); return true;
        case Op::Ror: shift<Op::Ror>(d, in); return true;
        case Op::Bld: d.set_reg(in.rd, d.with_t(d.reg(in.rd), in.bit)); return true;
        case Op::Bst: d.set_t(d.reg(in.rd), in.bit); return true;

        case Op::Mul: multiply<false, false, false>(d, in); return true;
        case Op::Muls: multiply<true, true, false>(d, in); return true;
        case Op::Mulsu: multiply<true, false, false>(d, in); return true;
        case Op::Fmul: multiply<false, false, true>(d, in); return true;
        case Op::Fmuls: multiply<true, true, true>(d, in); return true;
        case Op::Fmulsu: multiply<true, false, true>(d, in); return true;

        case Op::Ldd: d.set_reg(in.rd, d.load(d.pair(in.rr), in.k)); return true;
        case Op::LdX: d.set_reg(in.rd, d.load(d.pair(in.rr), 0)); return true;
        case Op::LdInc: {
            const auto p = d.pair(in.rr);
            const auto v = d.load(p, 0);
            d.set_pair(in.rr, d.step(p, 1));
            d.set_reg(in.rd, v);
            return true;
        }
        case Op::LdDec: {
            const auto p = d.step(d.pair(in.rr), -1);
            const auto v = d.load(p, 0);
            d.set_pair(in.rr, p);
            d.set_reg(in.rd, v);
            return true;
        }
        case Op::Std: d.store(d.pair(in.rr), in.k, d.reg(in.rd)); return true;
        case Op::StX: d.store(d.pair(in.rr), 0, d.reg(in.rd)); return true;
        case Op::StInc: {
            const auto p = d.pair(in.rr);
            d.store(p, 0, d.reg(in.rd));
            d.set_pair(in.rr, d.step(p, 1));
            return true;
        }
        case Op::StDec: {
            const auto p = d.step(d.pair(in.rr), -1);
            d.store(p, 0, d.reg(in.rd));
            d.set_pair(in.rr, p);
            return true;
        }
        case Op::In: case Op::Lds: d.set_reg(in.rd, d.load_at(in.k)); return true;
        case Op::Out: case Op::Sts: d.store_at(in.k, d.reg(in.rd)); return true;
        case Op::Push: d.push(d.reg(in.rd)); return true;
        case Op::Pop: d.set_reg(in.rd, d.pop()); return true;
        case Op::Lpm: d.set_reg(in.rd, d.load_flash(d.pair(kZ))); return true;
        case Op::LpmInc: {
            const auto z = d.pair(kZ);
            const auto v = d.load_flash(z);
            d.set_pair(kZ, d.step(z, 1));
            d.set_reg(in.rd, v);
            return true;
        }

        case Op::Sbi: d.write_bit(in.k, in.bit, true); return true;
        case Op::Cbi: d.write_bit(in.k, in.bit, false); return true;
        case Op::Sbic: d.skip(in, d.template bit<1>(d.load_at(in.k), in.bit), false); return true;
        case Op::Sbis: d.skip(in, d.template bit<1>(d.load_at(in.k), in.bit), true); return true;
        case Op::Sbrc: d.skip(in, d.template bit<1>(d.reg(in.rd), in.bit), false); return true;
        case Op::Sbrs: d.skip(in, d.template bit<1>(d.reg(in.rd), in.bit), true); return true;
        case Op::Cpse: d.skip(in, d.equal(d.reg(in.rd), d.reg(in.rr)), true); return true;

        case Op::Rjmp: case Op::Jmp: d.jump(in); return true;
        case Op::Ijmp: d.jump_indirect(d.pair(kZ)); return true;
        case Op::Rcall: case Op::Call: d.call(in); return true;
        case Op::Icall: d.call_indirect(d.pair(kZ)); return true;
        case Op::Ret: d.return_(); return true;
        case Op::Brbs: d.branch(in, d.status(in.bit), true); return true;
        case Op::Brbc: d.branch(in, d.status(in.bit), false); return true;
        case Op::Bset: d.set_status(in.bit, true); return true;
        case Op::Bclr: d.set_status(in.bit, false); return true;

        case Op::Illegal: case Op::Spm: case Op::Reti: case Op::Sleep: case Op::Break: case Op::Wdr: return false;
    }
    return false;
}

// Where a jump or call with its target in the instruction leads; `next` is the word address after it.
constexpr uint32_t target_of(const Insn& in, uint32_t next) {
    return in.op == Op::Jmp || in.op == Op::Call ? in.k : next + in.k;
}

}  // namespace sim::avr
