// What instructions do, written once.
//
// perform() runs an instruction over a Domain, which decides what a value is: a number in the interpreter (interp.h), a
// node of the JIT's expressions (src/jit/expressions.h). The order of the statements is part of the meaning: a read or
// write may reach a device, and an index changes before the register an instruction loads or stores is looked at.
//
// Values are 8, 16 or 32 bits; where an operation needs to be told, S is the size in bytes. A domain has
//
//   get(reg), set(reg, v)       A, B, D, X, Y, SP, CCR; Tmp, which is 0 and keeps nothing
//   pc_after(in)                the address behind the instruction
//   constant<S>(number)
//   add<S>(a, b), subtract<S>(a, b)              Sum
//   add<S>(a, b, carry), subtract<S>(a, b, carry)
//   both_bits, either_bit, one_bit(a, b)         and, or, xor
//   step<S>(v, number)          v + number
//   shifted<op, S>(v)           by one; ROR and ROL take the carry in
//   multiply(a, b), multiply_signed(a, b)        32 bits
//   divide<op>(high, low, by)   Division, of 32 bits or of the low 16
//   chosen(flag, a, b)          a if it is set
//   high(w), low(w), joined(h, l), extended(v)   (sign, 8 to 16); high_word(l), low_word(l)
//   adjusted(a, half, carry)    DAA: Sum
//   between<S>(from, to, part)  TBL, ETBL: Interpolation
//   zero<S>(v), sign<S>(v), bit<S>(v, n), known(bool)     flags
//   either(f, g), differ(f, g), inverse(f)
//   status(mask)                a flag of the CCR as it is
//   set_flags(mask, Status)     those of the CCR that the mask names
//   mask_interrupts()           SEI
//   load<S>(w), store<S>(w, v)  memory, the high byte first
//   branch(in, flag, when)      goes to in.target if the flag is `when`
//   jump(w)
//
// What is not here is each engine's own: what is the machine's (interrupts, WAI, STOP, the page register), and the fuzzy
// logic, whose loops are a program each.
#pragma once

#include <cstdint>

#include "hcs12/cpu_state.h"
#include "hcs12/isa.h"

namespace sim::hcs12 {

template <class Value, class Flag>
struct Sum {
    Value value;
    Flag carry;
    Flag half;
    Flag overflow;
};

template <class Flag>
struct Status {
    Flag h, n, z, v, c;
};

// Of a quotient that does not fit, or none, the domain says what the registers then hold.
template <class Value, class Flag>
struct Division {
    Value quotient;
    Value remainder;
    Status<Flag> status;
};

template <class Value, class Flag>
struct Interpolation {
    Value value;
    Flag rounds;
};

// Whether perform() has the operation.
constexpr bool has_shared_semantics(Op op) {
    switch (op) {
        case Op::Nop: case Op::Bra: case Op::Brn: case Op::Bhi: case Op::Bls: case Op::Bcc: case Op::Bcs: case Op::Bne:
        case Op::Beq: case Op::Bvc: case Op::Bvs: case Op::Bpl: case Op::Bmi: case Op::Bge: case Op::Blt: case Op::Bgt:
        case Op::Ble: case Op::Dbeq: case Op::Dbne: case Op::Tbeq: case Op::Tbne: case Op::Ibeq: case Op::Ibne:
        case Op::Brset: case Op::Brclr: case Op::Jmp: case Op::Jsr: case Op::Bsr: case Op::Rts: case Op::Ld:
        case Op::St: case Op::Add: case Op::Adc: case Op::Sub: case Op::Sbc: case Op::Cmp: case Op::And: case Op::Bit:
        case Op::Eor: case Op::Or: case Op::Maxr: case Op::Minr: case Op::Maxm: case Op::Minm: case Op::Lea:
        case Op::Psh: case Op::Pul: case Op::Tfr: case Op::Exg: case Op::Inr: case Op::Der: case Op::Neg: case Op::Com:
        case Op::Inc: case Op::Dec: case Op::Lsr: case Op::Rol: case Op::Ror: case Op::Asr: case Op::Asl: case Op::Clr:
        case Op::Tst: case Op::Bset: case Op::Bclr: case Op::Lsrd: case Op::Asld: case Op::Mov: case Op::Mul:
        case Op::Emul: case Op::Emuls: case Op::Idiv: case Op::Idivs: case Op::Fdiv: case Op::Ediv: case Op::Edivs:
        case Op::Emacs: case Op::Daa: case Op::Tbl: case Op::Etbl: case Op::Andcc: case Op::Orcc:
            return true;
        case Op::Call: case Op::Rtc: case Op::Mem: case Op::Rev: case Op::Revw: case Op::Wav: case Op::Wavr:
        case Op::Rti: case Op::Swi: case Op::Trap: case Op::Wai: case Op::Stop: case Op::Bgnd:
            return false;
    }
    return false;
}

namespace semantics {

inline constexpr uint8_t kNZV = ccr::kN | ccr::kZ | ccr::kV;
inline constexpr uint8_t kNZVC = kNZV | ccr::kC;

// The effective address of an operand; an index that steps does so here.
template <class D>
[[gnu::always_inline]] constexpr auto address(D& d, const Insn& in, const Operand& o) {
    const auto base = [&] { return o.base == Reg::Pc ? d.pc_after(in) : d.get(o.base); };
    const auto offset = [&](const auto& by) { return d.template add<2>(base(), by).value; };
    switch (o.mode) {
        case Mode::Direct: case Mode::Extended: return d.template constant<2>(o.value);
        case Mode::Offset: return d.template step<2>(base(), o.value);
        case Mode::PreStep: {
            const auto at = d.template step<2>(base(), o.value);
            d.set(o.base, at);
            return at;
        }
        case Mode::PostStep: {
            const auto at = base();
            d.set(o.base, d.template step<2>(at, o.value));
            return at;
        }
        case Mode::AddA: return offset(d.get(Reg::A));
        case Mode::AddB: return offset(d.get(Reg::B));
        case Mode::AddD: return offset(d.get(Reg::D));
        case Mode::Indirect: return d.template load<2>(d.template step<2>(base(), o.value));
        case Mode::IndirectD: return d.template load<2>(offset(d.get(Reg::D)));
        case Mode::None: case Mode::Register: case Mode::Imm8: case Mode::Imm16: break;
    }
    return d.template constant<2>(0);
}

template <unsigned S, class D>
[[gnu::always_inline]] constexpr auto operand(D& d, const Insn& in, const Operand& o) {
    switch (o.mode) {
        case Mode::Imm8: case Mode::Imm16: return d.template constant<S>(o.value);
        case Mode::Register: return d.get(o.base);
        case Mode::None: case Mode::Direct: case Mode::Extended: case Mode::Offset: case Mode::PreStep:
        case Mode::PostStep: case Mode::AddA: case Mode::AddB: case Mode::AddD: case Mode::Indirect: case Mode::IndirectD:
            break;
    }
    return d.template load<S>(address(d, in, o));
}

template <unsigned S, class D>
[[gnu::always_inline]] constexpr void logic_flags(D& d, const auto& r) {
    d.set_flags(kNZV, {d.known(false), d.template sign<S>(r), d.template zero<S>(r), d.known(false), d.known(false)});
}
template <unsigned S, class D>
[[gnu::always_inline]] constexpr void sum_flags(D& d, const auto& r, uint8_t mask = kNZVC) {
    d.set_flags(mask, {r.half, d.template sign<S>(r.value), d.template zero<S>(r.value), r.overflow, r.carry});
}

template <unsigned S, class D>
[[gnu::always_inline]] constexpr void load(D& d, const Insn& in) {
    const auto m = operand<S>(d, in, in.src);
    d.set(in.r1, m);
    logic_flags<S>(d, m);
}
// AND, BIT, EOR, OR
template <unsigned S, class D>
[[gnu::always_inline]] constexpr void logic(D& d, const Insn& in) {
    const auto m = operand<S>(d, in, in.src);
    const auto a = d.get(in.r1);
    const auto r = in.op == Op::Or ? d.either_bit(a, m) : in.op == Op::Eor ? d.one_bit(a, m) : d.both_bits(a, m);
    if (in.op != Op::Bit) {
        d.set(in.r1, r);
    }
    logic_flags<S>(d, r);
}
template <unsigned S, class D>
[[gnu::always_inline]] constexpr void sum(D& d, const Insn& in) {
    const auto m = operand<S>(d, in, in.src);
    const auto a = d.get(in.r1);
    const auto r = in.op == Op::Adc ? d.template add<S>(a, m, d.status(ccr::kC)) : d.template add<S>(a, m);
    d.set(in.r1, r.value);
    sum_flags<S>(d, r, S == 1 ? kNZVC | ccr::kH : kNZVC);  // (ADDD leaves H)
}
// SUB, SBC, CMP
template <unsigned S, class D>
[[gnu::always_inline]] constexpr void difference(D& d, const Insn& in) {
    const auto m = operand<S>(d, in, in.src);
    const auto a = d.get(in.r1);
    const auto r = in.op == Op::Sbc ? d.template subtract<S>(a, m, d.status(ccr::kC)) : d.template subtract<S>(a, m);
    if (in.op != Op::Cmp) {
        d.set(in.r1, r.value);
    }
    sum_flags<S>(d, r);
}

template <unsigned S, class D>
[[gnu::always_inline]] constexpr void store(D& d, const Insn& in) {
    const auto at = address(d, in, in.src);
    const auto v = d.get(in.r1);
    d.template store<S>(at, v);
    logic_flags<S>(d, v);
}

// The larger or smaller of the accumulator and memory; the flags are those of the comparison.
template <unsigned S, class D>
[[gnu::always_inline]] constexpr void extreme(D& d, const Insn& in) {
    const auto at = address(d, in, in.src);
    const auto m = d.template load<S>(at);
    const auto a = d.get(in.r1);
    const auto r = d.template subtract<S>(a, m);
    const bool largest = in.op == Op::Maxr || in.op == Op::Maxm;
    const auto v = largest ? d.chosen(r.carry, m, a) : d.chosen(r.carry, a, m);
    if (in.op == Op::Maxr || in.op == Op::Minr) {
        d.set(in.r1, v);
    } else {
        d.template store<S>(at, v);
    }
    sum_flags<S>(d, r);
}

// The new value of a byte (or of D), its flags set.
template <Op kOp, unsigned S, class D>
[[gnu::always_inline]] constexpr auto shift(D& d, const auto& m) {
    constexpr bool kLeft = kOp == Op::Asl || kOp == Op::Rol;
    const auto r = d.template shifted<kOp, S>(m);
    const auto out = d.template bit<S>(m, kLeft ? 8 * S - 1 : 0);
    const auto n = kOp == Op::Lsr ? d.known(false) : d.template sign<S>(r);
    d.set_flags(kNZVC, {d.known(false), n, d.template zero<S>(r), d.differ(n, out), out});
    return r;
}
template <Op kOp, class D>
[[gnu::always_inline]] constexpr auto modified(D& d, const auto& m) {
    if constexpr (kOp == Op::Neg) {
        const auto r = d.template subtract<1>(d.template constant<1>(0), m);
        sum_flags<1>(d, r);
        return r.value;
    } else if constexpr (kOp == Op::Com) {
        const auto r = d.one_bit(m, d.template constant<1>(0xFF));
        d.set_flags(kNZVC, {d.known(false), d.template sign<1>(r), d.template zero<1>(r), d.known(false), d.known(true)});
        return r;
    } else if constexpr (kOp == Op::Inc || kOp == Op::Dec) {  // the carry stays: they count in loops of long arithmetic
        const auto one = d.template constant<1>(1);
        const auto r = kOp == Op::Inc ? d.template add<1>(m, one) : d.template subtract<1>(m, one);
        sum_flags<1>(d, r, kNZV);
        return r.value;
    } else {
        return shift<kOp, 1>(d, m);
    }
}

template <Op kOp, class D>
[[gnu::always_inline]] constexpr void read_modify_write(D& d, const Insn& in) {
    if (in.src.mode == Mode::Register) {
        d.set(in.src.base, modified<kOp>(d, d.get(in.src.base)));
    } else {
        const auto at = address(d, in, in.src);
        d.template store<1>(at, modified<kOp>(d, d.template load<1>(at)));
    }
}

template <class D>
[[gnu::always_inline]] constexpr void clear(D& d, const Insn& in) {
    const auto zero = d.template constant<1>(0);
    if (in.src.mode == Mode::Register) {
        d.set(in.src.base, zero);
    } else {
        d.template store<1>(address(d, in, in.src), zero);
    }
    d.set_flags(kNZVC, {d.known(false), d.known(false), d.known(true), d.known(false), d.known(false)});
}

template <class D>
[[gnu::always_inline]] constexpr void change_bits(D& d, const Insn& in) {
    const auto at = address(d, in, in.src);
    const auto m = d.template load<1>(at);
    const auto r = in.op == Op::Bset ? d.either_bit(m, d.template constant<1>(in.mask))
                                     : d.both_bits(m, d.template constant<1>(uint8_t(~in.mask)));
    d.template store<1>(at, r);
    logic_flags<1>(d, r);
}

template <class D>
[[gnu::always_inline]] constexpr void branch_on_bits(D& d, const Insn& in) {
    const auto m = d.template load<1>(address(d, in, in.src));
    const auto mask = d.template constant<1>(in.mask);
    const auto wrong = d.both_bits(in.op == Op::Brset ? d.one_bit(m, d.template constant<1>(0xFF)) : m, mask);
    d.branch(in, d.template zero<1>(wrong), true);
}

template <unsigned S, class D>
[[gnu::always_inline]] constexpr void count(D& d, const Insn& in, int by, bool when_zero) {
    const auto v = by == 0 ? d.get(in.r1) : d.template step<S>(d.get(in.r1), by);
    if (by != 0) {
        d.set(in.r1, v);
    }
    d.branch(in, d.template zero<S>(v), when_zero);
}
template <class D>
[[gnu::always_inline]] constexpr void count(D& d, const Insn& in, int by, bool when_zero) {
    if (is_wide(in.r1)) {
        count<2>(d, in, by, when_zero);
    } else {
        count<1>(d, in, by, when_zero);
    }
}

template <unsigned S, class D>
[[gnu::always_inline]] constexpr void push(D& d, const auto& v) {
    const auto at = d.template step<2>(d.get(Reg::Sp), -int(S));
    d.set(Reg::Sp, at);
    d.template store<S>(at, v);
}
template <unsigned S, class D>
[[gnu::always_inline]] constexpr auto pull(D& d) {
    const auto at = d.get(Reg::Sp);
    d.set(Reg::Sp, d.template step<2>(at, int(S)));
    return d.template load<S>(at);
}

// Table A-5. An 8-bit register goes to a 16-bit one with its sign.
template <class D>
[[gnu::always_inline]] constexpr void transfer(D& d, const Insn& in) {
    const auto v = d.get(in.r1);
    if (!is_wide(in.r1) && is_wide(in.r2)) {
        d.set(in.r2, d.extended(v));
    } else if (is_wide(in.r1) && !is_wide(in.r2)) {
        d.set(in.r2, d.low(v));
    } else {
        d.set(in.r2, v);
    }
}
template <class D>
[[gnu::always_inline]] constexpr void exchange(D& d, const Insn& in) {
    const auto v = d.get(in.r1);
    const auto w = d.get(in.r2);
    if (is_wide(in.r1) == is_wide(in.r2)) {
        d.set(in.r2, v);
        d.set(in.r1, w);
    } else if (is_wide(in.r2)) {
        d.set(in.r2, d.joined(d.template constant<1>(0), v));
        if (in.r2 != Reg::D || in.r1 == Reg::Ccr) {  // (otherwise r1 is part of what was just written)
            d.set(in.r1, d.low(w));
        }
    } else if (in.r1 == Reg::D && in.r2 == Reg::A) {
        d.set(Reg::D, d.joined(d.low(v), w));
    } else {
        d.set(in.r1, d.joined(d.template constant<1>(in.r2 == Reg::A ? 0x00 : 0xFF), in.r1 == Reg::D && in.r2 == Reg::B ? d.low(v) : w));
        if (in.r1 != Reg::D || in.r2 != Reg::B) {
            d.set(in.r2, d.low(v));
        }
    }
}

template <class D>
[[gnu::always_inline]] constexpr void change_ccr(D& d, const Insn& in) {
    constexpr uint8_t kFlags = kNZVC | ccr::kH;
    const bool sets = in.op == Op::Orcc;
    const auto touched = uint8_t(sets ? in.mask : ~in.mask);
    if ((touched & ~kFlags) == 0) {
        const auto to = d.known(sets);
        d.set_flags(touched, {to, to, to, to, to});
    } else if (sets && touched == ccr::kI) {
        d.mask_interrupts();
    } else {
        const auto mask = d.template constant<1>(in.mask);
        d.set(Reg::Ccr, sets ? d.either_bit(d.get(Reg::Ccr), mask) : d.both_bits(d.get(Reg::Ccr), mask));
    }
}

template <Op kOp, class D>
[[gnu::always_inline]] constexpr void divide(D& d) {
    constexpr bool kLong = kOp == Op::Ediv || kOp == Op::Edivs;
    const auto r = d.template divide<kOp>(kLong ? d.get(Reg::Y) : d.template constant<2>(0), d.get(Reg::D), d.get(Reg::X));
    d.set(kLong ? Reg::Y : Reg::X, r.quotient);
    d.set(Reg::D, r.remainder);
    d.set_flags(kOp == Op::Idiv || kOp == Op::Fdiv ? kNZVC & ~ccr::kN : kNZVC, r.status);
}

template <class D>
[[gnu::always_inline]] constexpr void product(D& d, const auto& p) {
    d.set(Reg::Y, d.high_word(p));
    d.set(Reg::D, d.low_word(p));
    d.set_flags(ccr::kN | ccr::kZ | ccr::kC,
                {d.known(false), d.template sign<4>(p), d.template zero<4>(p), d.known(false), d.template bit<4>(p, 15)});
}

template <unsigned S, class D>
[[gnu::always_inline]] constexpr void look_up(D& d, const Insn& in) {
    const auto at = address(d, in, in.src);
    const auto from = d.template load<S>(at);
    const auto r = d.template between<S>(from, d.template load<S>(d.template step<2>(at, int(S))), d.get(Reg::B));
    d.set(S == 1 ? Reg::A : Reg::D, r.value);
    d.set_flags(ccr::kN | ccr::kZ | ccr::kC,
                {d.known(false), d.template sign<S>(r.value), d.template zero<S>(r.value), d.known(false), r.rounds});
}

}  // namespace semantics

// For an operation has_shared_semantics() names; false for any other, and nothing is done.
template <class D>
[[gnu::always_inline]] constexpr bool perform(D& d, const Insn& in) {
    using namespace semantics;
    const auto when = [&](const auto& flag, bool is) {
        d.branch(in, flag, is);
        return true;
    };
    const auto n = [&] { return d.status(ccr::kN); };
    const auto z = [&] { return d.status(ccr::kZ); };
    const auto v = [&] { return d.status(ccr::kV); };
    const auto c = [&] { return d.status(ccr::kC); };
    switch (in.op) {
        case Op::Nop: return true;

        case Op::Bra: return when(d.known(true), true);
        case Op::Brn: return when(d.known(false), true);
        case Op::Bhi: return when(d.either(c(), z()), false);
        case Op::Bls: return when(d.either(c(), z()), true);
        case Op::Bcc: return when(c(), false);
        case Op::Bcs: return when(c(), true);
        case Op::Bne: return when(z(), false);
        case Op::Beq: return when(z(), true);
        case Op::Bvc: return when(v(), false);
        case Op::Bvs: return when(v(), true);
        case Op::Bpl: return when(n(), false);
        case Op::Bmi: return when(n(), true);
        case Op::Bge: return when(d.differ(n(), v()), false);
        case Op::Blt: return when(d.differ(n(), v()), true);
        case Op::Bgt: return when(d.either(d.differ(n(), v()), z()), false);
        case Op::Ble: return when(d.either(d.differ(n(), v()), z()), true);
        case Op::Dbeq: count(d, in, -1, true); return true;
        case Op::Dbne: count(d, in, -1, false); return true;
        case Op::Tbeq: count(d, in, 0, true); return true;
        case Op::Tbne: count(d, in, 0, false); return true;
        case Op::Ibeq: count(d, in, 1, true); return true;
        case Op::Ibne: count(d, in, 1, false); return true;
        case Op::Brset: case Op::Brclr: branch_on_bits(d, in); return true;

        case Op::Jmp: d.jump(address(d, in, in.src)); return true;
        case Op::Jsr: case Op::Bsr: {
            const auto to = in.op == Op::Bsr ? d.template constant<2>(in.target) : address(d, in, in.src);
            push<2>(d, d.pc_after(in));
            d.jump(to);
            return true;
        }
        case Op::Rts: d.jump(pull<2>(d)); return true;

        case Op::Ld:
            if (is_wide(in.r1)) {
                load<2>(d, in);
            } else {
                load<1>(d, in);
            }
            return true;
        case Op::And: case Op::Bit: case Op::Eor: case Op::Or:
            if (is_wide(in.r1)) {
                logic<2>(d, in);
            } else {
                logic<1>(d, in);
            }
            return true;
        case Op::Add: case Op::Adc:
            if (is_wide(in.r1)) {
                sum<2>(d, in);
            } else {
                sum<1>(d, in);
            }
            return true;
        case Op::Sub: case Op::Sbc: case Op::Cmp:
            if (is_wide(in.r1)) {
                difference<2>(d, in);
            } else {
                difference<1>(d, in);
            }
            return true;
        case Op::St:
            if (is_wide(in.r1)) {
                store<2>(d, in);
            } else {
                store<1>(d, in);
            }
            return true;
        case Op::Maxr: case Op::Minr: case Op::Maxm: case Op::Minm:
            if (is_wide(in.r1)) {
                extreme<2>(d, in);
            } else {
                extreme<1>(d, in);
            }
            return true;
        case Op::Lea: d.set(in.r1, address(d, in, in.src)); return true;
        case Op::Psh:
            if (is_wide(in.r1)) {
                push<2>(d, d.get(in.r1));
            } else {
                push<1>(d, d.get(in.r1));
            }
            return true;
        case Op::Pul:
            if (is_wide(in.r1)) {
                d.set(in.r1, pull<2>(d));
            } else {
                d.set(in.r1, pull<1>(d));
            }
            return true;
        case Op::Tfr: transfer(d, in); return true;
        case Op::Exg: exchange(d, in); return true;
        case Op::Inr: case Op::Der: {
            const auto r = d.template step<2>(d.get(in.r1), in.op == Op::Inr ? 1 : -1);
            d.set(in.r1, r);
            d.set_flags(ccr::kZ, {d.known(false), d.known(false), d.template zero<2>(r), d.known(false), d.known(false)});
            return true;
        }

        case Op::Neg: read_modify_write<Op::Neg>(d, in); return true;
        case Op::Com: read_modify_write<Op::Com>(d, in); return true;
        case Op::Inc: read_modify_write<Op::Inc>(d, in); return true;
        case Op::Dec: read_modify_write<Op::Dec>(d, in); return true;
        case Op::Lsr: read_modify_write<Op::Lsr>(d, in); return true;
        case Op::Rol: read_modify_write<Op::Rol>(d, in); return true;
        case Op::Ror: read_modify_write<Op::Ror>(d, in); return true;
        case Op::Asr: read_modify_write<Op::Asr>(d, in); return true;
        case Op::Asl: read_modify_write<Op::Asl>(d, in); return true;
        case Op::Clr: clear(d, in); return true;
        case Op::Tst: {
            const auto m = operand<1>(d, in, in.src);
            d.set_flags(kNZVC, {d.known(false), d.template sign<1>(m), d.template zero<1>(m), d.known(false), d.known(false)});
            return true;
        }
        case Op::Bset: case Op::Bclr: change_bits(d, in); return true;
        case Op::Lsrd: d.set(Reg::D, shift<Op::Lsr, 2>(d, d.get(Reg::D))); return true;
        case Op::Asld: d.set(Reg::D, shift<Op::Asl, 2>(d, d.get(Reg::D))); return true;
        case Op::Mov:
            if (is_wide(in.r1)) {
                const auto m = operand<2>(d, in, in.src);
                d.template store<2>(address(d, in, in.dst), m);
            } else {
                const auto m = operand<1>(d, in, in.src);
                d.template store<1>(address(d, in, in.dst), m);
            }
            return true;

        case Op::Mul: {
            const auto p = d.low_word(d.multiply(d.get(Reg::A), d.get(Reg::B)));
            d.set(Reg::D, p);
            d.set_flags(ccr::kC, {d.known(false), d.known(false), d.known(false), d.known(false), d.template bit<2>(p, 7)});
            return true;
        }
        case Op::Emul: product(d, d.multiply(d.get(Reg::D), d.get(Reg::Y))); return true;
        case Op::Emuls: product(d, d.multiply_signed(d.get(Reg::D), d.get(Reg::Y))); return true;
        case Op::Idiv: divide<Op::Idiv>(d); return true;
        case Op::Idivs: divide<Op::Idivs>(d); return true;
        case Op::Fdiv: divide<Op::Fdiv>(d); return true;
        case Op::Ediv: divide<Op::Ediv>(d); return true;
        case Op::Edivs: divide<Op::Edivs>(d); return true;
        case Op::Emacs: {
            const auto p = d.multiply_signed(d.template load<2>(d.get(Reg::X)), d.template load<2>(d.get(Reg::Y)));
            const auto at = d.template constant<2>(in.src.value);
            const auto sum = d.template load<4>(at);
            const auto r = d.template add<4>(sum, p);
            d.template store<4>(at, r.value);
            // (the carry is that from the low word to the high one)
            sum_flags<4>(d, Sum{r.value, d.template add<2>(d.low_word(sum), d.low_word(p)).carry, r.half, r.overflow});
            return true;
        }
        case Op::Daa: {
            const auto r = d.adjusted(d.get(Reg::A), d.status(ccr::kH), c());
            d.set(Reg::A, r.value);
            sum_flags<1>(d, r);
            return true;
        }
        case Op::Tbl: look_up<1>(d, in); return true;
        case Op::Etbl: look_up<2>(d, in); return true;
        case Op::Andcc: case Op::Orcc: change_ccr(d, in); return true;

        case Op::Call: case Op::Rtc: case Op::Mem: case Op::Rev: case Op::Revw: case Op::Wav: case Op::Wavr:
        case Op::Rti: case Op::Swi: case Op::Trap: case Op::Wai: case Op::Stop: case Op::Bgnd:
            return false;
    }
    return false;
}

}  // namespace sim::hcs12
