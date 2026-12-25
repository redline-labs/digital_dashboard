// What instructions do, written once.
//
// perform() runs an instruction over a Domain, which decides what a value is: a number in the interpreter (interp.h), a
// node of the JIT's intermediate form (jit/build_ir.cpp), a P-code varnode for the decompiler (lift.h). The order of
// the statements is part of the meaning: flags are set before the result is stored, because the destination may be PSW.
//
// What a domain does not share is what is not arithmetic: where an operand's address leads, the system stack, and how
// control moves. A domain has
//
//   Value, Flag
//   read<S>(operand)            the value, with a pointer stepped down before and up after; S: bytes
//   write<S>(operand, value)
//   constant<S>(number)
//   add<S>(a, b), subtract<S>(a, b)              Sum{value, carry, overflow}
//   add<S>(a, b, carry), subtract<S>(a, b, carry)
//   compare<S>(a, b)            a subtraction nobody wants the value of
//   both_bits, either_bit, one_bit<S>(a, b)      and, or, xor
//   complement<S>(a), zero_extend(byte), sign_extend(byte), step(word, number)
//   shifted<op>(word, n)        by 1 to 15
//   shifted_by<op>(word, operand)                Shifted{value, out}: `out` is 32 bits, the word shifted in the half it
//                               started in, and what left it in the other
//   multiply(is_signed, a, b)   32 bits; low(p), high(p)
//   divide<is_long, is_signed>(operand)          Divided{quotient, remainder, overflow}, of MD
//   set_md(low, high)
//   leading(word)               the zeros in front of its first one; of zero, none
//   read_bit(operand, n), bit_value(word, n)     a bit as a word; with_bit(word, n, bit)
//   zero<S>(v), sign<S>(v), least<S>(v), bit(v, n), any(v, mask), known(bool)     flags; least: v is the lowest
//                               negative number
//   wide(p)                     a signed product needs more than its low half
//   invert(f), both(f, g), either(f, g), differ(f, g)
//   defined(overflow, f)        f, of a division's result, which an overflow leaves without a meaning
//   n(), c(), v(), z(), e(), user(k)             PSW's flags as they are
//   set_flags(n, c, v, z, e), set_nze(n, z, e)
//   branch(insn, condition), branch_changing(insn, condition, value): which also writes `value` to the operand
//   jump_far(insn), jump_indirect(insn, condition, word)
//   call_near(insn, condition), call_indirect(insn, condition, word), call_far(insn), return_near(), return_far()
//   push(word), pop()
//
// What is not here is not about values: EXT, traps, interrupts, resets and the watchdog are each engine's own, as are
// PCALL and RETP, which nothing here has met.
#pragma once

#include <cstdint>

#include "c166/isa.h"

namespace sim::c166 {

// Where an operand is, for a domain with registers and memory to go to (the JIT resolves operands its own way):
//
//   reg<S>(r), set_reg<S>(r, v)
//   near(word)                  an address through the page pointers, or the page or segment an EXT names
//   near_at(number)             the same, of an address in the instruction
//   near_indexed(r, number)     [Rr + number]
//   direct(number)              a special function register or a bit-addressable word
//   load<S>(address), store<S>(address, value)
template <unsigned S, class D>
[[gnu::always_inline]] constexpr auto read_operand(D& d, const Operand& o, bool ext_regs) -> typename D::Value {
    switch (o.mode) {
        case Mode::None: break;
        case Mode::Reg: return d.template reg<S>(o.r);
        case Mode::Imm: return d.template constant<S>(o.v);
        case Mode::Mem: return d.template load<S>(d.near_at(o.v));
        case Mode::Sfr: return d.template load<S>(d.direct(sfr_address(o.v, ext_regs)));
        case Mode::BitWord: return d.template load<S>(d.direct(bit_word_address(o.v, ext_regs)));
        case Mode::Ind: return d.template load<S>(d.near(d.template reg<2>(o.r)));
        case Mode::IndInc: {
            const auto a = d.template reg<2>(o.r);
            const auto v = d.template load<S>(d.near(a));
            d.template set_reg<2>(o.r, d.step(a, S));
            return v;
        }
        case Mode::IndDec: {
            const auto a = d.step(d.template reg<2>(o.r), 0x10000u - S);
            d.template set_reg<2>(o.r, a);
            return d.template load<S>(d.near(a));
        }
        case Mode::IndOff: return d.template load<S>(d.near_indexed(o.r, o.v));
    }
    return d.template constant<S>(0);
}

template <unsigned S, class D>
[[gnu::always_inline]] constexpr void write_operand(D& d, const Operand& o, bool ext_regs, const typename D::Value& v) {
    switch (o.mode) {
        case Mode::None: case Mode::Imm: return;
        case Mode::Reg: d.template set_reg<S>(o.r, v); return;
        case Mode::Mem: d.template store<S>(d.near_at(o.v), v); return;
        case Mode::Sfr: d.template store<S>(d.direct(sfr_address(o.v, ext_regs)), v); return;
        case Mode::BitWord: d.template store<S>(d.direct(bit_word_address(o.v, ext_regs)), v); return;
        case Mode::Ind: d.template store<S>(d.near(d.template reg<2>(o.r)), v); return;
        case Mode::IndInc: {
            const auto a = d.template reg<2>(o.r);
            d.template store<S>(d.near(a), v);
            d.template set_reg<2>(o.r, d.step(a, S));
            return;
        }
        case Mode::IndDec: {
            const auto a = d.step(d.template reg<2>(o.r), 0x10000u - S);
            d.template set_reg<2>(o.r, a);
            d.template store<S>(d.near(a), v);
            return;
        }
        case Mode::IndOff: d.template store<S>(d.near_indexed(o.r, o.v), v); return;
    }
}

template <class Value, class Flag>
struct Sum {
    Value value;
    Flag carry;
    Flag overflow;
};

// Whether perform() has the operation.
constexpr bool has_shared_semantics(Op op) {
    switch (op) {
        case Op::Add: case Op::Addc: case Op::Sub: case Op::Subc: case Op::Cmp: case Op::Xor: case Op::And:
        case Op::Or: case Op::Mov: case Op::MovBz: case Op::MovBs: case Op::Neg: case Op::Cpl: case Op::CmpAdd:
        case Op::Shl: case Op::Shr: case Op::Rol: case Op::Ror: case Op::Ashr: case Op::Mul: case Op::Mulu:
        case Op::Div: case Op::Divu: case Op::Divl: case Op::Divlu: case Op::Prior: case Op::Bclr: case Op::Bset:
        case Op::Bmov: case Op::Bmovn: case Op::Band: case Op::Bor: case Op::Bxor: case Op::Bcmp: case Op::Bfld:
        case Op::Jmpr: case Op::Jmpa: case Op::Jmpi: case Op::Jmps: case Op::Jb: case Op::Jbc: case Op::Jnb:
        case Op::Jnbs: case Op::Calla: case Op::Calli: case Op::Callr: case Op::Calls: case Op::Ret: case Op::Rets:
        case Op::Push: case Op::Pop: case Op::Scxt: case Op::Nop:
            return true;
        case Op::Illegal: case Op::Mac: case Op::Pcall: case Op::Trap: case Op::Retp: case Op::Reti: case Op::Ext:
        case Op::Idle: case Op::Pwrdn: case Op::Srst: case Op::Srvwdt: case Op::Diswdt: case Op::Enwdt:
        case Op::Einit: case Op::Sbrk:
            return false;
    }
    return false;
}

template <class Value, class Wide>
struct Shifted {
    Value value;
    Wide out;
};
template <class Value, class Flag>
struct Divided {
    Value quotient;
    Value remainder;
    Flag overflow;
};

// Whether a condition code (JMPR's or an extended one) holds.
template <class D>
[[gnu::always_inline]] constexpr auto holds(D& d, uint8_t code) -> typename D::Flag {
    switch (code) {
        case cc::kUc: return d.known(true);
        case cc::kNet: return d.invert(d.either(d.z(), d.e()));
        case cc::kZ: return d.z();
        case cc::kNz: return d.invert(d.z());
        case cc::kV: return d.v();
        case cc::kNv: return d.invert(d.v());
        case cc::kN: return d.n();
        case cc::kNn: return d.invert(d.n());
        case cc::kC: return d.c();
        case cc::kNc: return d.invert(d.c());
        case cc::kSgt: return d.invert(d.either(d.z(), d.differ(d.n(), d.v())));
        case cc::kSle: return d.either(d.z(), d.differ(d.n(), d.v()));
        case cc::kSlt: return d.differ(d.n(), d.v());
        case cc::kSge: return d.invert(d.differ(d.n(), d.v()));
        case cc::kUgt: return d.invert(d.either(d.z(), d.c()));
        case cc::kUle: return d.either(d.z(), d.c());
        case cc::kNusr0: return d.invert(d.user(0));
        case cc::kNusr1: return d.invert(d.user(1));
        case cc::kUsr0: return d.user(0);
        case cc::kUsr1: return d.user(1);
        default: return d.known(false);
    }
}

// The operation is a template argument so that an engine that has just switched on it does not test it again. The first
// four are what programs mostly do, and inline whatever else is in the switch: left to the compiler, they are calls. Each
// is 7% of the block engine.
namespace semantics {

template <Op kOp, unsigned S, class D>
[[gnu::always_inline]] constexpr void arithmetic(D& d, const Insn& in) {
    const auto a = d.template read<S>(in.a);
    const auto b = d.template read<S>(in.b);
    const auto set = [&](const auto& r, auto zero) {
        d.set_flags(d.template sign<S>(r.value), r.carry, r.overflow, zero, d.template least<S>(b));
    };
    if constexpr (kOp == Op::Cmp) {
        const auto r = d.template compare<S>(a, b);
        set(r, d.template zero<S>(r.value));
        return;
    }
    const bool chained = kOp == Op::Addc || kOp == Op::Subc;
    const bool adds = kOp == Op::Add || kOp == Op::Addc;
    const auto r = chained ? (adds ? d.template add<S>(a, b, d.c()) : d.template subtract<S>(a, b, d.c()))
                           : (adds ? d.template add<S>(a, b) : d.template subtract<S>(a, b));
    // after a carry, Z tells whether all of a long result is zero
    set(r, chained ? d.both(d.z(), d.template zero<S>(r.value)) : d.template zero<S>(r.value));
    d.template write<S>(in.a, r.value);
}

template <Op kOp, unsigned S, class D>
[[gnu::always_inline]] constexpr void logic(D& d, const Insn& in) {
    const auto a = d.template read<S>(in.a);
    const auto b = d.template read<S>(in.b);
    const auto r = kOp == Op::And ? d.template both_bits<S>(a, b)
                   : kOp == Op::Or ? d.template either_bit<S>(a, b)
                                     : d.template one_bit<S>(a, b);
    d.set_flags(d.template sign<S>(r), d.known(false), d.known(false), d.template zero<S>(r), d.template least<S>(b));
    d.template write<S>(in.a, r);
}

template <unsigned S, class D>
constexpr void set_moved(D& d, const typename D::Value& v) {
    d.set_nze(d.template sign<S>(v), d.template zero<S>(v), d.template least<S>(v));
}

template <Op kOp, unsigned S, class D>
[[gnu::always_inline]] constexpr void one_operand(D& d, const Insn& in) {
    if constexpr (kOp == Op::Mov) {
        const auto v = d.template read<S>(in.b);
        set_moved<S>(d, v);
        d.template write<S>(in.a, v);
        return;
    }
    const auto a = d.template read<S>(in.a);
    if constexpr (kOp == Op::Neg) {
        const auto r = d.template subtract<S>(d.template constant<S>(0), a);
        d.set_flags(d.template sign<S>(r.value), r.carry, r.overflow, d.template zero<S>(r.value), d.template least<S>(a));
        d.template write<S>(in.a, r.value);
        return;
    }
    const auto r = d.template complement<S>(a);
    d.set_flags(d.template sign<S>(r), d.known(false), d.known(false), d.template zero<S>(r), d.template least<S>(a));
    d.template write<S>(in.a, r);
}

// N is a bit, Z that it is clear, and the others are clear.
template <class D>
constexpr void set_tested(D& d, const typename D::Flag& bit) {
    d.set_flags(bit, d.known(false), d.known(false), d.invert(bit), d.known(false));
}

template <Op kOp, class D>
[[gnu::always_inline]] constexpr void change_bit(D& d, const Insn& in) {
    const auto w = d.template read<2>(in.a);
    const unsigned n = in.aux & 15u;
    const auto was = d.bit(w, n);
    set_tested(d, was);
    const uint32_t mask = 1u << n;
    d.template write<2>(in.a, kOp == Op::Bset ? d.template either_bit<2>(w, d.template constant<2>(mask))
                                                : d.template both_bits<2>(w, d.template constant<2>(0xFFFFu & ~mask)));
}

template <class D>
constexpr void compare_and_step(D& d, const Insn& in) {
    const auto a = d.template read<2>(in.a);
    const auto b = d.template read<2>(in.b);
    const auto r = d.template compare<2>(a, b);
    d.set_flags(d.template sign<2>(r.value), r.carry, r.overflow, d.template zero<2>(r.value), d.template least<2>(b));
    d.template write<2>(in.a, d.step(a, uint32_t(int32_t(int8_t(in.aux)))));
}

// C is the last bit shifted out, and V, to the right, that a one was lost before it.
template <Op kOp, class D>
constexpr void shift(D& d, const Insn& in) {
    constexpr bool kLeft = kOp == Op::Shl || kOp == Op::Rol;
    const auto a = d.template read<2>(in.a);
    const auto finish = [&](const auto& v, const auto& carry, const auto& lost) {
        d.set_flags(d.template sign<2>(v), carry, lost, d.template zero<2>(v), d.known(false));
        d.template write<2>(in.a, v);
    };
    if (in.b.mode != Mode::Imm) {
        const auto r = d.template shifted_by<kOp>(a, in.b);
        finish(r.value, d.bit(r.out, kLeft ? 16 : 15), kLeft ? d.known(false) : d.any(r.out, 0x7FFF));
        return;
    }
    const unsigned n = in.b.v & 15u;
    if (n == 0) {
        finish(a, d.known(false), d.known(false));
        return;
    }
    const auto v = d.template shifted<kOp>(a, n);
    finish(v, d.bit(a, kLeft ? 16 - n : n - 1), kLeft ? d.known(false) : d.any(a, (1u << (n - 1)) - 1));
}

template <Op kOp, class D>
constexpr void multiply(D& d, const Insn& in) {
    const auto a = d.template read<2>(in.a);
    const auto b = d.template read<2>(in.b);
    const auto p = d.multiply(kOp == Op::Mul, a, b);
    const auto low = d.low(p);
    const auto high = d.high(p);
    d.set_md(low, high);
    d.set_flags(d.template sign<4>(p), d.known(false), kOp == Op::Mul ? d.wide(p) : d.any(p, 0xFFFF'0000),
                d.template zero<4>(p), d.known(false));
}

template <Op kOp, class D>
constexpr void divide(D& d, const Insn& in) {
    const auto r = d.template divide<kOp == Op::Divl || kOp == Op::Divlu, kOp == Op::Div || kOp == Op::Divl>(in.a);
    d.set_md(r.quotient, r.remainder);
    d.set_flags(d.defined(r.overflow, d.template sign<2>(r.quotient)), d.known(false), r.overflow,
                d.defined(r.overflow, d.template zero<2>(r.quotient)), d.known(false));
}

template <Op kOp, class D>
constexpr void move_bit(D& d, const Insn& in) {
    const auto from = d.read_bit(in.b, in.aux >> 4);
    const auto w = d.template read<2>(in.a);
    set_tested(d, d.bit(from, 0));
    const auto v = kOp == Op::Bmov ? from : d.template one_bit<2>(from, d.template constant<2>(1));
    d.template write<2>(in.a, d.with_bit(w, in.aux & 15u, v));
}

// N, C, V and Z are the two bits' exclusive or, and, or, and nor, whichever of them is stored.
template <Op kOp, class D>
constexpr void combine_bits(D& d, const Insn& in) {
    const auto from = d.read_bit(in.b, in.aux >> 4);
    const auto w = d.template read<2>(in.a);
    const auto to = d.bit_value(w, in.aux & 15u);
    const auto both = d.template both_bits<2>(from, to);
    const auto either = d.template either_bit<2>(from, to);
    const auto one = d.template one_bit<2>(from, to);
    d.set_flags(d.bit(one, 0), d.bit(both, 0), d.bit(either, 0), d.invert(d.bit(either, 0)), d.known(false));
    if constexpr (kOp != Op::Bcmp) {
        d.template write<2>(in.a, d.with_bit(w, in.aux & 15u, kOp == Op::Band ? both : kOp == Op::Bor ? either : one));
    }
}

template <class D>
constexpr void set_field(D& d, const Insn& in) {
    const auto w = d.template read<2>(in.a);
    const auto kept = d.template both_bits<2>(w, d.template constant<2>(0xFFFFu & ~uint32_t(in.b.v)));
    const auto v = d.template either_bit<2>(kept, d.template constant<2>(in.target));
    d.set_flags(d.template sign<2>(v), d.known(false), d.known(false), d.template zero<2>(v), d.known(false));
    d.template write<2>(in.a, v);
}

// JBC jumps if the bit is set, and clears it; JNBS if it is clear, and sets it.
template <Op kOp, class D>
constexpr void branch_and_change(D& d, const Insn& in) {
    const auto w = d.template read<2>(in.a);
    const auto set = d.bit(w, in.aux);
    set_tested(d, set);
    const uint32_t mask = 1u << in.aux;
    if constexpr (kOp == Op::Jbc) {
        d.branch_changing(in, set, d.template both_bits<2>(w, d.template constant<2>(0xFFFFu & ~mask)));
    } else {
        d.branch_changing(in, d.invert(set), d.template either_bit<2>(w, d.template constant<2>(mask)));
    }
}

}  // namespace semantics

// For an operation has_shared_semantics() names; false for any other, and nothing is done.
template <class D>
[[gnu::always_inline]] constexpr bool perform(D& d, const Insn& in) {
    switch (in.op) {
        case Op::Add:
            in.byte ? semantics::arithmetic<Op::Add, 1>(d, in) : semantics::arithmetic<Op::Add, 2>(d, in);
            return true;
        case Op::Addc:
            in.byte ? semantics::arithmetic<Op::Addc, 1>(d, in) : semantics::arithmetic<Op::Addc, 2>(d, in);
            return true;
        case Op::Sub:
            in.byte ? semantics::arithmetic<Op::Sub, 1>(d, in) : semantics::arithmetic<Op::Sub, 2>(d, in);
            return true;
        case Op::Subc:
            in.byte ? semantics::arithmetic<Op::Subc, 1>(d, in) : semantics::arithmetic<Op::Subc, 2>(d, in);
            return true;
        case Op::Cmp:
            in.byte ? semantics::arithmetic<Op::Cmp, 1>(d, in) : semantics::arithmetic<Op::Cmp, 2>(d, in);
            return true;
        case Op::Xor:
            in.byte ? semantics::logic<Op::Xor, 1>(d, in) : semantics::logic<Op::Xor, 2>(d, in);
            return true;
        case Op::And:
            in.byte ? semantics::logic<Op::And, 1>(d, in) : semantics::logic<Op::And, 2>(d, in);
            return true;
        case Op::Or:
            in.byte ? semantics::logic<Op::Or, 1>(d, in) : semantics::logic<Op::Or, 2>(d, in);
            return true;
        case Op::Mov:
            in.byte ? semantics::one_operand<Op::Mov, 1>(d, in) : semantics::one_operand<Op::Mov, 2>(d, in);
            return true;
        case Op::Neg:
            in.byte ? semantics::one_operand<Op::Neg, 1>(d, in) : semantics::one_operand<Op::Neg, 2>(d, in);
            return true;
        case Op::Cpl:
            in.byte ? semantics::one_operand<Op::Cpl, 1>(d, in) : semantics::one_operand<Op::Cpl, 2>(d, in);
            return true;
        case Op::MovBz: case Op::MovBs: {
            const auto b = d.template read<1>(in.b);
            d.set_nze(in.op == Op::MovBs ? d.template sign<1>(b) : d.known(false), d.template zero<1>(b), d.known(false));
            d.template write<2>(in.a, in.op == Op::MovBs ? d.sign_extend(b) : d.zero_extend(b));
            return true;
        }
        case Op::Bclr: semantics::change_bit<Op::Bclr>(d, in); return true;
        case Op::Bset: semantics::change_bit<Op::Bset>(d, in); return true;

        case Op::CmpAdd: semantics::compare_and_step(d, in); return true;
        case Op::Shl: semantics::shift<Op::Shl>(d, in); return true;
        case Op::Shr: semantics::shift<Op::Shr>(d, in); return true;
        case Op::Rol: semantics::shift<Op::Rol>(d, in); return true;
        case Op::Ror: semantics::shift<Op::Ror>(d, in); return true;
        case Op::Ashr: semantics::shift<Op::Ashr>(d, in); return true;
        case Op::Mul: semantics::multiply<Op::Mul>(d, in); return true;
        case Op::Mulu: semantics::multiply<Op::Mulu>(d, in); return true;
        case Op::Div: semantics::divide<Op::Div>(d, in); return true;
        case Op::Divu: semantics::divide<Op::Divu>(d, in); return true;
        case Op::Divl: semantics::divide<Op::Divl>(d, in); return true;
        case Op::Divlu: semantics::divide<Op::Divlu>(d, in); return true;
        case Op::Prior: {
            const auto v = d.template read<2>(in.b);
            d.set_flags(d.known(false), d.known(false), d.known(false), d.template zero<2>(v), d.known(false));
            d.template write<2>(in.a, d.leading(v));
            return true;
        }

        case Op::Bmov: semantics::move_bit<Op::Bmov>(d, in); return true;
        case Op::Bmovn: semantics::move_bit<Op::Bmovn>(d, in); return true;
        case Op::Band: semantics::combine_bits<Op::Band>(d, in); return true;
        case Op::Bor: semantics::combine_bits<Op::Bor>(d, in); return true;
        case Op::Bxor: semantics::combine_bits<Op::Bxor>(d, in); return true;
        case Op::Bcmp: semantics::combine_bits<Op::Bcmp>(d, in); return true;
        case Op::Bfld: semantics::set_field(d, in); return true;

        case Op::Jmpr: case Op::Jmpa: d.branch(in, holds(d, in.cc)); return true;
        case Op::Jmps: d.jump_far(in); return true;
        case Op::Jmpi: d.jump_indirect(in, holds(d, in.cc), d.template read<2>(in.b)); return true;
        case Op::Jb: case Op::Jnb: {
            const auto set = d.bit(d.template read<2>(in.a), in.aux);
            d.branch(in, in.op == Op::Jb ? set : d.invert(set));
            return true;
        }
        case Op::Jbc: semantics::branch_and_change<Op::Jbc>(d, in); return true;
        case Op::Jnbs: semantics::branch_and_change<Op::Jnbs>(d, in); return true;
        case Op::Calla: d.call_near(in, holds(d, in.cc)); return true;
        case Op::Callr: d.call_near(in, d.known(true)); return true;
        case Op::Calli: d.call_indirect(in, holds(d, in.cc), d.template read<2>(in.b)); return true;
        case Op::Calls: d.call_far(in); return true;
        case Op::Ret: d.return_near(); return true;
        case Op::Rets: d.return_far(); return true;

        case Op::Push: {
            const auto v = d.template read<2>(in.a);
            semantics::set_moved<2>(d, v);
            d.push(v);
            return true;
        }
        case Op::Pop: {
            const auto v = d.pop();
            semantics::set_moved<2>(d, v);
            d.template write<2>(in.a, v);
            return true;
        }

        case Op::Scxt: {
            const auto old = d.template read<2>(in.a);
            const auto v = d.template read<2>(in.b);
            d.push(old);
            d.template write<2>(in.a, v);
            return true;
        }
        case Op::Nop: return true;

        case Op::Illegal: case Op::Mac: case Op::Pcall: case Op::Trap: case Op::Retp: case Op::Reti: case Op::Ext:
        case Op::Idle: case Op::Pwrdn: case Op::Srst: case Op::Srvwdt: case Op::Diswdt: case Op::Enwdt:
        case Op::Einit: case Op::Sbrk:
            return false;
    }
    return false;
}

}  // namespace sim::c166
