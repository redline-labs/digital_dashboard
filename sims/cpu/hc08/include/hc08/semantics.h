// What instructions do, written once.
//
// perform() runs an instruction over a Domain, which decides what a value is: a number in the interpreter (interp.h), a
// node of the JIT's expressions (src/jit/expressions.h), a P-code varnode for the decompiler (lift.h). The order of the
// statements is part of the meaning: a read or write may reach a device.
//
// Values are 8 or 16 bits; where an operation needs to be told, S is the size in bytes. A domain has
//
//   a(), x(), h(), hx(), sp(), and set_a(v), ...
//   constant<S>(number)
//   add<S>(a, b), subtract<S>(a, b)              Sum
//   add<S>(a, b, carry), subtract<S>(a, b, carry)
//   both_bits, either_bit, one_bit(a, b)         and, or, xor
//   complement(a), swapped(a), step<S>(v, number)
//   shifted<op>(m)              by one; ROR and ROL take the carry in
//   multiply(a, b)              16 bits
//   divide(w, b)                Division: 16 bits by 8
//   times(flag, number)         the number if the flag is set, else 0
//   high(w), low(w), joined(h, l)
//   zero<S>(v), sign<S>(v), bit<S>(v, n), equal(a, b), above(a, number), known(bool)     flags
//   either(f, g), differ(f, g)
//   status(n)                   a flag of the CCR as it is; irq_pin()
//   set_flags<mask>(Status)     those of the CCR that the mask names
//   mask_interrupts(on)         CLI holds interrupts off for one more instruction
//   ccr(), set_ccr(v)           all of it as a byte
//   load(w), store(w, v)        a byte of memory; load_word(w), store_word(w, v): two, the high one first
//   push(v), pull()
//   branch(in, flag, when)      goes to target_of() if the flag is `when`
//   jump(w), call(w), call_to(in), return_()
//
// What is not here is not about values: RTI, SWI, STOP and WAIT are each engine's own.
#pragma once

#include <cstdint>

#include "hc08/bytes.h"
#include "hc08/cpu_state.h"
#include "hc08/isa.h"

namespace sim::hc08 {

template <class Value, class Flag>
struct Sum {
    Value value;
    Flag carry;
    Flag half;
    Flag overflow;
};

// What the manual leaves undefined (a quotient that does not fit) is the domain's: `quotient` and `remainder` are what
// A and H then hold.
template <class Value, class Flag>
struct Division {
    Value quotient;
    Value remainder;
    Flag zero;
    Flag overflow;
};

template <class Flag>
struct Status {
    Flag h, v, n, z, c;
};

// Whether perform() has the operation.
constexpr bool has_shared_semantics(Op op) {
    switch (op) {
        case Op::Brset: case Op::Brclr: case Op::Bset: case Op::Bclr: case Op::Bra: case Op::Brn: case Op::Bhi:
        case Op::Bls: case Op::Bcc: case Op::Bcs: case Op::Bne: case Op::Beq: case Op::Bhcc: case Op::Bhcs:
        case Op::Bpl: case Op::Bmi: case Op::Bmc: case Op::Bms: case Op::Bil: case Op::Bih: case Op::Bge:
        case Op::Blt: case Op::Bgt: case Op::Ble: case Op::Bsr: case Op::Neg: case Op::Com: case Op::Lsr:
        case Op::Ror: case Op::Asr: case Op::Lsl: case Op::Rol: case Op::Dec: case Op::Inc: case Op::Tst:
        case Op::Clr: case Op::Cbeq: case Op::Dbnz: case Op::Mov: case Op::Ldhx: case Op::Sthx: case Op::Cphx:
        case Op::Aix: case Op::Ais: case Op::Sub: case Op::Cmp: case Op::Sbc: case Op::Cpx: case Op::And:
        case Op::Bit: case Op::Lda: case Op::Sta: case Op::Eor: case Op::Adc: case Op::Ora: case Op::Add:
        case Op::Jmp: case Op::Jsr: case Op::Ldx: case Op::Stx: case Op::Mul: case Op::Div: case Op::Nsa:
        case Op::Daa: case Op::Rts: case Op::Tap: case Op::Tpa: case Op::Pula: case Op::Psha: case Op::Pulx:
        case Op::Pshx: case Op::Pulh: case Op::Pshh: case Op::Clrh: case Op::Txs: case Op::Tsx: case Op::Tax:
        case Op::Txa: case Op::Clc: case Op::Sec: case Op::Cli: case Op::Sei: case Op::Rsp: case Op::Nop:
            return true;
        case Op::Illegal: case Op::Rti: case Op::Swi: case Op::Stop: case Op::Wait:
            return false;
    }
    return false;
}

// Where a branch or BSR leads; `next` is the address after it. The offset is the last byte of the instruction.
constexpr uint16_t target_of(const Insn& in, uint16_t next) {
    const bool prefixed = in.mode == Mode::Sp1 || in.mode == Mode::Sp2;
    return uint16_t(next + sext8(in.b[in.length - (prefixed ? 3 : 2)]));
}

namespace semantics {

inline constexpr uint8_t kLogic = ccr::kV | ccr::kN | ccr::kZ;
inline constexpr uint8_t kCompare = kLogic | ccr::kC;

// The effective address of a memory mode (for the two-operand MOVs, that of the first).
template <class D>
[[gnu::always_inline]] constexpr auto address(D& d, const Insn& in) {
    switch (in.mode) {
        case Mode::Dir: case Mode::DirDir: case Mode::DirIxP: return d.template constant<2>(in.b[0]);
        case Mode::Ext: return d.template constant<2>(in.word());
        case Mode::Ix: case Mode::IxPlus: return d.hx();
        case Mode::Ix1: case Mode::Ix1Plus: return d.template step<2>(d.hx(), in.b[0]);
        case Mode::Ix2: return d.template step<2>(d.hx(), in.word());
        case Mode::Sp1: return d.template step<2>(d.sp(), in.b[0]);
        case Mode::Sp2: return d.template step<2>(d.sp(), in.word());
        case Mode::None: case Mode::Inh: case Mode::InhA: case Mode::InhX: case Mode::Imm: case Mode::Imm16:
        case Mode::Rel: case Mode::ImmDir:
            break;
    }
    return d.template constant<2>(0);
}

template <class D>
[[gnu::always_inline]] constexpr auto operand(D& d, const Insn& in) {
    return in.mode == Mode::Imm ? d.template constant<1>(in.b[0]) : d.load(address(d, in));
}

template <unsigned S, class D>
[[gnu::always_inline]] constexpr void logic_flags(D& d, const auto& r) {
    d.template set_flags<kLogic>(
        {d.known(false), d.known(false), d.template sign<S>(r), d.template zero<S>(r), d.known(false)});
}

// The operation is a template argument so that an engine that has just switched on it does not test it again.
template <Op kOp, class D>
[[gnu::always_inline]] constexpr void add(D& d, const Insn& in) {
    const auto m = operand(d, in);
    const auto r = kOp == Op::Adc ? d.template add<1>(d.a(), m, d.status(0)) : d.template add<1>(d.a(), m);
    d.set_a(r.value);
    d.template set_flags<kCompare | ccr::kH>(
        {r.half, r.overflow, d.template sign<1>(r.value), d.template zero<1>(r.value), r.carry});
}

template <class D>
[[gnu::always_inline]] constexpr void compare_flags(D& d, const auto& r, const auto& n, const auto& z) {
    d.template set_flags<kCompare>({d.known(false), r.overflow, n, z, r.carry});
}

template <Op kOp, class D>
[[gnu::always_inline]] constexpr void subtract(D& d, const Insn& in) {
    const auto m = operand(d, in);
    const auto r = [&] [[gnu::always_inline]] {
        if constexpr (kOp == Op::Cpx) {
            return d.template subtract<1>(d.x(), m);
        } else if constexpr (kOp == Op::Sbc) {
            return d.template subtract<1>(d.a(), m, d.status(0));
        } else {
            return d.template subtract<1>(d.a(), m);
        }
    }();
    if constexpr (kOp == Op::Sub || kOp == Op::Sbc) {
        d.set_a(r.value);
    }
    compare_flags(d, r, d.template sign<1>(r.value), d.template zero<1>(r.value));
}

template <Op kOp, class D>
[[gnu::always_inline]] constexpr void logic(D& d, const Insn& in) {
    const auto m = operand(d, in);
    const auto r = kOp == Op::Ora ? d.either_bit(d.a(), m) : kOp == Op::Eor ? d.one_bit(d.a(), m) : d.both_bits(d.a(), m);
    if constexpr (kOp != Op::Bit) {
        d.set_a(r);
    }
    logic_flags<1>(d, r);
}

// The new value of a byte in a register or in memory, its flags set.
template <Op kOp, class D>
[[gnu::always_inline]] constexpr auto modified(D& d, const auto& m) {
    if constexpr (kOp == Op::Neg) {
        const auto r = d.template subtract<1>(d.template constant<1>(0), m);
        compare_flags(d, r, d.template sign<1>(r.value), d.template zero<1>(r.value));
        return r.value;
    } else if constexpr (kOp == Op::Com) {
        const auto r = d.complement(m);
        d.template set_flags<kCompare>(
            {d.known(false), d.known(false), d.template sign<1>(r), d.template zero<1>(r), d.known(true)});
        return r;
    } else if constexpr (kOp == Op::Inc || kOp == Op::Dec) {
        // (the carry stays: they count in loops of long arithmetic)
        const auto one = d.template constant<1>(1);
        const auto r = kOp == Op::Inc ? d.template add<1>(m, one) : d.template subtract<1>(m, one);
        d.template set_flags<kLogic>(
            {d.known(false), r.overflow, d.template sign<1>(r.value), d.template zero<1>(r.value), d.known(false)});
        return r.value;
    } else {
        static_assert(kOp == Op::Lsr || kOp == Op::Ror || kOp == Op::Asr || kOp == Op::Lsl || kOp == Op::Rol);
        const auto r = d.template shifted<kOp>(m);
        const auto out = d.template bit<1>(m, kOp == Op::Lsl || kOp == Op::Rol ? 7 : 0);
        const auto n = kOp == Op::Lsr ? d.known(false) : d.template sign<1>(r);
        d.template set_flags<kCompare>({d.known(false), d.differ(n, out), n, d.template zero<1>(r), out});
        return r;
    }
}

template <Op kOp, class D>
[[gnu::always_inline]] constexpr void read_modify_write(D& d, const Insn& in) {
    if (in.mode == Mode::InhA) {
        d.set_a(modified<kOp>(d, d.a()));
    } else if (in.mode == Mode::InhX) {
        d.set_x(modified<kOp>(d, d.x()));
    } else {
        const auto at = address(d, in);
        d.store(at, modified<kOp>(d, d.load(at)));
    }
}

template <class D>
[[gnu::always_inline]] constexpr void test(D& d, const Insn& in) {
    logic_flags<1>(d, in.mode == Mode::InhA ? d.a() : in.mode == Mode::InhX ? d.x() : d.load(address(d, in)));
}

template <class D>
[[gnu::always_inline]] constexpr void clear(D& d, const Insn& in) {
    const auto zero = d.template constant<1>(0);
    if (in.mode == Mode::InhA) {
        d.set_a(zero);
    } else if (in.mode == Mode::InhX) {
        d.set_x(zero);
    } else {
        d.store(address(d, in), zero);
    }
    d.template set_flags<kLogic>({d.known(false), d.known(false), d.known(false), d.known(true), d.known(false)});
}

template <class D>
[[gnu::always_inline]] constexpr void compare_and_branch(D& d, const Insn& in) {
    if (in.mode == Mode::InhA || in.mode == Mode::InhX) {
        d.branch(in, d.equal(in.mode == Mode::InhA ? d.a() : d.x(), d.template constant<1>(in.b[0])), true);
        return;
    }
    const auto m = d.load(address(d, in));
    if (in.mode == Mode::IxPlus || in.mode == Mode::Ix1Plus) {
        d.set_hx(d.template step<2>(d.hx(), 1));
    }
    d.branch(in, d.equal(d.a(), m), true);
}

template <class D>
[[gnu::always_inline]] constexpr void decrement_and_branch(D& d, const Insn& in) {
    const auto less = [&](const auto& v) { return d.template step<1>(v, -1); };
    const auto go = [&](const auto& v) { d.branch(in, d.template zero<1>(v), false); };
    if (in.mode == Mode::InhA) {
        const auto r = less(d.a());
        d.set_a(r);
        go(r);
    } else if (in.mode == Mode::InhX) {
        const auto r = less(d.x());
        d.set_x(r);
        go(r);
    } else {
        const auto at = address(d, in);
        const auto r = less(d.load(at));
        d.store(at, r);
        go(r);
    }
}

template <class D>
[[gnu::always_inline]] constexpr void move(D& d, const Insn& in) {
    const auto v = in.mode == Mode::ImmDir ? d.template constant<1>(in.b[0]) : d.load(address(d, in));
    if (in.mode == Mode::DirIxP) {
        const auto to = d.hx();
        d.set_hx(d.template step<2>(to, 1));
        d.store(to, v);
    } else if (in.mode == Mode::IxPlus) {
        d.set_hx(d.template step<2>(d.hx(), 1));
        d.store(d.template constant<2>(in.b[0]), v);
    } else {
        d.store(d.template constant<2>(in.b[1]), v);
    }
    logic_flags<1>(d, v);
}

template <class D>
[[gnu::always_inline]] constexpr auto word_operand(D& d, const Insn& in) {
    return in.mode == Mode::Imm16 ? d.template constant<2>(in.word()) : d.load_word(d.template constant<2>(in.b[0]));
}

// The correction makes the sum of two BCD numbers one again.
template <class D>
[[gnu::always_inline]] constexpr void adjust_decimal(D& d) {
    const auto a = d.a();
    const auto low = d.either(d.status(4), d.above(d.both_bits(a, d.template constant<1>(0x0F)), 9));
    const auto high = d.either(d.status(0), d.above(a, 0x99));
    const auto r = d.template add<1>(a, d.either_bit(d.times(low, 0x06), d.times(high, 0x60)));
    d.set_a(r.value);
    compare_flags(d, Sum{r.value, high, r.half, r.overflow}, d.template sign<1>(r.value), d.template zero<1>(r.value));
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
    switch (in.op) {
        case Op::Nop: return true;

        case Op::Brset: case Op::Brclr: {
            const auto set = d.template bit<1>(d.load(d.template constant<2>(in.b[0])), in.bit);
            d.template set_flags<ccr::kC>({d.known(false), d.known(false), d.known(false), d.known(false), set});
            return when(set, in.op == Op::Brset);
        }
        case Op::Bset: case Op::Bclr: {
            const auto at = d.template constant<2>(in.b[0]);
            const auto m = d.load(at);
            d.store(at, in.op == Op::Bset ? d.either_bit(m, d.template constant<1>(1u << in.bit))
                                          : d.both_bits(m, d.template constant<1>(~(1u << in.bit))));
            return true;
        }

        case Op::Bra: return when(d.known(true), true);
        case Op::Brn: return when(d.known(false), true);
        case Op::Bhi: return when(d.either(d.status(0), d.status(1)), false);
        case Op::Bls: return when(d.either(d.status(0), d.status(1)), true);
        case Op::Bcc: return when(d.status(0), false);
        case Op::Bcs: return when(d.status(0), true);
        case Op::Bne: return when(d.status(1), false);
        case Op::Beq: return when(d.status(1), true);
        case Op::Bhcc: return when(d.status(4), false);
        case Op::Bhcs: return when(d.status(4), true);
        case Op::Bpl: return when(d.status(2), false);
        case Op::Bmi: return when(d.status(2), true);
        case Op::Bmc: return when(d.status(3), false);
        case Op::Bms: return when(d.status(3), true);
        case Op::Bil: return when(d.irq_pin(), false);
        case Op::Bih: return when(d.irq_pin(), true);
        case Op::Bge: return when(d.differ(d.status(2), d.status(7)), false);
        case Op::Blt: return when(d.differ(d.status(2), d.status(7)), true);
        case Op::Bgt: return when(d.either(d.status(1), d.differ(d.status(2), d.status(7))), false);
        case Op::Ble: return when(d.either(d.status(1), d.differ(d.status(2), d.status(7))), true);
        case Op::Bsr: d.call_to(in); return true;
        case Op::Jmp: d.jump(address(d, in)); return true;
        case Op::Jsr: d.call(address(d, in)); return true;
        case Op::Rts: d.return_(); return true;

        case Op::Neg: read_modify_write<Op::Neg>(d, in); return true;
        case Op::Com: read_modify_write<Op::Com>(d, in); return true;
        case Op::Lsr: read_modify_write<Op::Lsr>(d, in); return true;
        case Op::Ror: read_modify_write<Op::Ror>(d, in); return true;
        case Op::Asr: read_modify_write<Op::Asr>(d, in); return true;
        case Op::Lsl: read_modify_write<Op::Lsl>(d, in); return true;
        case Op::Rol: read_modify_write<Op::Rol>(d, in); return true;
        case Op::Dec: read_modify_write<Op::Dec>(d, in); return true;
        case Op::Inc: read_modify_write<Op::Inc>(d, in); return true;
        case Op::Tst: test(d, in); return true;
        case Op::Clr: clear(d, in); return true;
        case Op::Cbeq: compare_and_branch(d, in); return true;
        case Op::Dbnz: decrement_and_branch(d, in); return true;
        case Op::Mov: move(d, in); return true;

        case Op::Ldhx: {
            const auto v = word_operand(d, in);
            d.set_hx(v);
            logic_flags<2>(d, v);
            return true;
        }
        case Op::Sthx: {
            const auto v = d.hx();
            d.store_word(d.template constant<2>(in.b[0]), v);
            logic_flags<2>(d, v);
            return true;
        }
        case Op::Cphx: {
            const auto m = word_operand(d, in);
            const auto r = d.template subtract<2>(d.hx(), m);
            compare_flags(d, r, d.template sign<2>(r.value), d.template zero<2>(r.value));
            return true;
        }
        case Op::Aix: d.set_hx(d.template step<2>(d.hx(), sext8(in.b[0]))); return true;
        case Op::Ais: d.set_sp(d.template step<2>(d.sp(), sext8(in.b[0]))); return true;

        case Op::Add: add<Op::Add>(d, in); return true;
        case Op::Adc: add<Op::Adc>(d, in); return true;
        case Op::Sub: subtract<Op::Sub>(d, in); return true;
        case Op::Sbc: subtract<Op::Sbc>(d, in); return true;
        case Op::Cmp: subtract<Op::Cmp>(d, in); return true;
        case Op::Cpx: subtract<Op::Cpx>(d, in); return true;
        case Op::And: logic<Op::And>(d, in); return true;
        case Op::Ora: logic<Op::Ora>(d, in); return true;
        case Op::Eor: logic<Op::Eor>(d, in); return true;
        case Op::Bit: logic<Op::Bit>(d, in); return true;
        case Op::Lda: {
            const auto v = operand(d, in);
            d.set_a(v);
            logic_flags<1>(d, v);
            return true;
        }
        case Op::Ldx: {
            const auto v = operand(d, in);
            d.set_x(v);
            logic_flags<1>(d, v);
            return true;
        }
        case Op::Sta: case Op::Stx: {
            const auto at = address(d, in);
            const auto v = in.op == Op::Sta ? d.a() : d.x();
            d.store(at, v);
            logic_flags<1>(d, v);
            return true;
        }

        case Op::Mul: {
            const auto p = d.multiply(d.x(), d.a());
            d.set_a(d.low(p));
            d.set_x(d.high(p));
            d.template set_flags<ccr::kH | ccr::kC>(
                {d.known(false), d.known(false), d.known(false), d.known(false), d.known(false)});
            return true;
        }
        case Op::Div: {
            const auto r = d.divide(d.joined(d.h(), d.a()), d.x());
            d.set_a(r.quotient);
            d.set_h(r.remainder);
            d.template set_flags<ccr::kZ | ccr::kC>({d.known(false), d.known(false), d.known(false), r.zero, r.overflow});
            return true;
        }
        case Op::Nsa: d.set_a(d.swapped(d.a())); return true;
        case Op::Daa: adjust_decimal(d); return true;
        case Op::Tap: d.set_ccr(d.a()); return true;
        case Op::Tpa: d.set_a(d.ccr()); return true;
        case Op::Pula: d.set_a(d.pull()); return true;
        case Op::Psha: d.push(d.a()); return true;
        case Op::Pulx: d.set_x(d.pull()); return true;
        case Op::Pshx: d.push(d.x()); return true;
        case Op::Pulh: d.set_h(d.pull()); return true;
        case Op::Pshh: d.push(d.h()); return true;
        case Op::Clrh: d.set_h(d.template constant<1>(0)); return true;
        case Op::Txs: d.set_sp(d.template step<2>(d.hx(), -1)); return true;
        case Op::Tsx: d.set_hx(d.template step<2>(d.sp(), 1)); return true;
        case Op::Tax: d.set_x(d.a()); return true;
        case Op::Txa: d.set_a(d.x()); return true;
        case Op::Clc: case Op::Sec:
            d.template set_flags<ccr::kC>(
                {d.known(false), d.known(false), d.known(false), d.known(false), d.known(in.op == Op::Sec)});
            return true;
        case Op::Cli: d.mask_interrupts(false); return true;
        case Op::Sei: d.mask_interrupts(true); return true;
        case Op::Rsp: d.set_sp(d.joined(d.high(d.sp()), d.template constant<1>(0xFF))); return true;

        case Op::Illegal: case Op::Rti: case Op::Swi: case Op::Stop: case Op::Wait: return false;
    }
    return false;
}

}  // namespace sim::hc08
