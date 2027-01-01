// What instructions do, written once.
//
// perform() runs an instruction over a Domain, which decides what a value is: a number in the interpreter (interp.h),
// an expression for the JIT to find native code for (src/jit/expressions.h), P-code for the decompiler (lift.h). The
// order of the statements is part of the meaning: an access may reach a device, or be refused and leave what follows
// undone.
//
// A Value has 32 bits, a Flag is one. A domain has
//
//   gpr(n), set_gpr(n, v)
//   condition(), set_condition(f)           PSR's C
//   constant(number), pc()                  (pc: the instruction's own address, a number)
//   add(a, b), subtract(a, b)
//   add(a, b, carry), subtract(a, b, no_borrow)      Sum; the second is a - b - 1 + no_borrow
//   multiply(a, b), divide<kSigned>(a, b)   (of -2^31 by -1: -2^31)
//   both_bits, either_bit, one_bit(a, b)    and, or, xor
//   complement(a), low<S>(a), extended<S>(a)         its S low bytes, with zeros or with their sign above
//   leading_zeros(a), reversed_bits(a)
//   shift_left(a, n), shift_right(a, n), shift_algebraic(a, n)      n: 0 to 63
//   rotated(a, n)                           left, n a number from 1 to 31
//   select(flag, a, b), number(flag)        the latter 0 or 1
//   is(f, bool), both(f, g)                 flags
//   less<kSigned>(a, b), equal(a, b), zero(a), bit(a, n)            (n a number)
//   load<S>(ea), store<S>(ea, v)            an access may stop the instruction: ask stopped() after it
//   literal(address)                        a word at a number, which is part of the code
//   list(write)                             what follows, as long as the result lives, is one list of words
//   divide_by_zero_if(flag)                 may stop
//   branch(in, to, flag)                    if the flag is set
//   code_address(v)                         without bit 0, which does not count in a register (measured)
//   jump(in, to), call(in, to)              to a Value; the link register has been written
//   privileged()                            may stop: not for a user's program
//   control_register(n), set_control_register(n, v), change_flags(set, flags)
//   hold_interrupts()                       idly4's
//
// What is not here is not about values: trap, rte, rfi, bkpt, stop, wait and doze are each engine's own.
#pragma once

#include <cstdint>

#include "mcore/cpu_state.h"
#include "mcore/isa.h"

namespace sim::mcore {

template <class Value, class Flag>
struct Sum {
    Value value;
    Flag carry;
};

// Whether perform() has the operation.
constexpr bool has_shared_semantics(Op op) {
    switch (op) {
        case Op::Undecoded: case Op::Unsupported: case Op::Count_: case Op::Bkpt: case Op::Rte: case Op::Rfi:
        case Op::Stop: case Op::Wait: case Op::Doze: case Op::Trap:
        // The manuals have loopt, and this core does not: it takes it for an illegal instruction (measured)
        case Op::Loopt:
            return false;
        case Op::Sync: case Op::Idly4: case Op::Mvc: case Op::Mvcv: case Op::Ldq: case Op::Stq: case Op::Ldm:
        case Op::Stm: case Op::Dect: case Op::Decf: case Op::Inct: case Op::Incf: case Op::Jmp: case Op::Jsr:
        case Op::Ff1: case Op::Brev: case Op::Dispatch: case Op::Xtrb: case Op::Zextb: case Op::Sextb: case Op::Zexth:
        case Op::Sexth: case Op::Declt: case Op::Tstnbz: case Op::Decgt: case Op::Decne: case Op::Clrt: case Op::Clrf:
        case Op::Abs: case Op::Not: case Op::Movt: case Op::Mult: case Op::Subu: case Op::Addc: case Op::Subc:
        case Op::Movf: case Op::Lsr: case Op::Cmphs: case Op::Cmplt: case Op::Tst: case Op::Cmpne: case Op::Mfcr:
        case Op::Psrclr: case Op::Psrset: case Op::Mov: case Op::Bgenr: case Op::Rsub: case Op::Ixw: case Op::And:
        case Op::Xor: case Op::Mtcr: case Op::Asr: case Op::Lsl: case Op::Addu: case Op::Ixh: case Op::Or:
        case Op::Andn:
        case Op::Addi: case Op::Cmplti: case Op::Subi: case Op::Rsubi: case Op::Cmpnei: case Op::Bmaski: case Op::Divu:
        case Op::Andi: case Op::Bclri: case Op::Bgeni: case Op::Divs: case Op::Bseti: case Op::Btsti: case Op::Xsr:
        case Op::Rotli: case Op::Asrc: case Op::Asri: case Op::Lslc: case Op::Lsli: case Op::Lsrc: case Op::Lsri:
        case Op::Movi: case Op::Mulsh: case Op::Lrw: case Op::Jmpi: case Op::Jsri: case Op::Bt: case Op::Bf:
        case Op::Br:
        case Op::Bsr: case Op::Ld: case Op::St: case Op::Ldb: case Op::Stb: case Op::Ldh: case Op::Sth:
            return true;
    }
    return false;
}

// Where Dispatch's tables are: entries of 32 bytes in the 16 KB block of the pc, one table in each half of it. r4's low
// byte is the entry, unless r12 has counted below zero; then the jump is to 8 bytes into the table (measured).
namespace dispatch {
inline constexpr uint32_t kBlock = ~0x3FFFu;
inline constexpr unsigned kIndex = 4;
inline constexpr unsigned kCount = 12;
inline constexpr uint32_t kEntryShift = 5;
inline constexpr uint32_t kCountedOut = 8;
}  // namespace dispatch

namespace semantics {

// The shifts by a register take its low six bits: from 32 on everything is shifted out.
template <class D>
[[gnu::always_inline]] constexpr auto amount(D& d, const Insn& in) {
    return d.both_bits(d.gpr(in.y), d.constant(63));
}

template <class D>
[[gnu::always_inline]] constexpr bool decrement_and_test(D& d, const Insn& in, const auto& test) {
    const auto r = d.subtract(d.gpr(in.x), d.constant(1));
    d.set_gpr(in.x, r);
    d.set_condition(test(r));
    return true;
}

// A shift by one whose lost bit goes to C.
template <class D>
[[gnu::always_inline]] constexpr bool shift_into_condition(D& d, const Insn& in, unsigned lost, const auto& shifted) {
    const auto v = d.gpr(in.x);
    const auto r = shifted(v);
    const auto f = d.bit(v, lost);
    d.set_gpr(in.x, r);
    d.set_condition(f);
    return true;
}

template <unsigned S, class D>
[[gnu::always_inline]] constexpr bool load(D& d, const Insn& in) {
    if (const auto v = d.template load<S>(d.add(d.gpr(in.y), d.constant(in.imm))); !d.stopped()) {
        d.set_gpr(in.x, v);
    }
    return true;
}
template <unsigned S, class D>
[[gnu::always_inline]] constexpr bool store(D& d, const Insn& in) {
    d.template store<S>(d.add(d.gpr(in.y), d.constant(in.imm)), d.gpr(in.x));
    return true;
}

// `count` registers from `first` on, around the end, at `ea` and up. One that is refused leaves the ones before it
// done.
template <bool kWrite, class D>
[[gnu::always_inline]] constexpr bool multiple(D& d, unsigned base, unsigned first, unsigned count) {
    const auto ea = d.gpr(base);
    [[maybe_unused]] const auto one_list = d.list(kWrite);
    for (unsigned k = 0; k < count && !d.stopped(); ++k) {
        const unsigned n = (first + k) % kRegisters;
        const auto at = k == 0 ? ea : d.add(ea, d.constant(4 * k));
        if constexpr (kWrite) {
            d.template store<4>(at, d.gpr(n));
        } else if (const auto v = d.template load<4>(at); !d.stopped()) {
            d.set_gpr(n, v);
        }
    }
    return true;
}

// The link register is written after the target has been read: jsr r15 goes to where r15 pointed (measured).
template <class D>
[[gnu::always_inline]] constexpr bool call(D& d, const Insn& in, const auto& to) {
    d.set_gpr(kLinkRegister, d.constant(d.pc() + kInstructionSize));
    d.call(in, to);
    return true;
}

}  // namespace semantics

// For an operation has_shared_semantics() names; false for any other, and nothing is done. An instruction that is
// refused is stopped() after it, and the domain has done with it what there is to do.
template <class D>
[[gnu::always_inline]] constexpr bool perform(D& d, const Insn& in) {
    using namespace semantics;
    const auto x = [&] [[gnu::always_inline]] { return d.gpr(in.x); };
    const auto y = [&] [[gnu::always_inline]] { return d.gpr(in.y); };
    const auto number = [&] [[gnu::always_inline]] { return d.constant(in.imm); };
    const auto set = [&] [[gnu::always_inline]] (const auto& v) {
        d.set_gpr(in.x, v);
        return true;
    };
    const auto test = [&] [[gnu::always_inline]] (const auto& f) {
        d.set_condition(f);
        return true;
    };
    switch (in.op) {
        case Op::Mov: return set(y());
        case Op::Movi: return set(number());
        case Op::Bgeni: return set(d.constant(1u << in.imm));
        case Op::Bmaski: return set(d.constant(in.imm >= 32 ? ~0u : (1u << in.imm) - 1));
        case Op::Bgenr: return set(d.shift_left(d.constant(1), amount(d, in)));
        case Op::Movt: return set(d.select(d.condition(), y(), x()));
        case Op::Movf: return set(d.select(d.condition(), x(), y()));
        case Op::Clrt: return set(d.select(d.condition(), d.constant(0), x()));
        case Op::Clrf: return set(d.select(d.condition(), x(), d.constant(0)));
        case Op::Mvc: return set(d.number(d.condition()));
        case Op::Mvcv: return set(d.number(d.is(d.condition(), false)));
        case Op::Inct: return set(d.add(x(), d.number(d.condition())));
        case Op::Incf: return set(d.add(x(), d.number(d.is(d.condition(), false))));
        case Op::Dect: return set(d.subtract(x(), d.number(d.condition())));
        case Op::Decf: return set(d.subtract(x(), d.number(d.is(d.condition(), false))));

        case Op::Addu: return set(d.add(x(), y()));
        case Op::Addi: return set(d.add(x(), number()));
        case Op::Subu: return set(d.subtract(x(), y()));
        case Op::Subi: return set(d.subtract(x(), number()));
        case Op::Rsub: return set(d.subtract(y(), x()));
        case Op::Rsubi: return set(d.subtract(number(), x()));
        case Op::Addc: {
            const auto r = d.add(x(), y(), d.condition());
            d.set_gpr(in.x, r.value);
            return test(r.carry);
        }
        case Op::Subc: {
            const auto r = d.subtract(x(), y(), d.condition());
            d.set_gpr(in.x, r.value);
            return test(r.carry);
        }
        case Op::Ixh: return set(d.add(x(), d.shift_left(y(), d.constant(1))));
        case Op::Ixw: return set(d.add(x(), d.shift_left(y(), d.constant(2))));
        case Op::Mult: return set(d.multiply(x(), y()));
        case Op::Mulsh: return set(d.multiply(d.template extended<2>(x()), d.template extended<2>(y())));
        case Op::Divu: case Op::Divs: {
            const auto by = y();
            d.divide_by_zero_if(d.zero(by));
            if (d.stopped()) {
                return true;
            }
            return set(in.op == Op::Divs ? d.template divide<true>(x(), by) : d.template divide<false>(x(), by));
        }
        case Op::Abs: {
            const auto v = x();
            return set(d.select(d.template less<true>(v, d.constant(0)), d.subtract(d.constant(0), v), v));
        }
        case Op::Not: return set(d.complement(x()));
        case Op::Zextb: return set(d.template low<1>(x()));
        case Op::Zexth: return set(d.template low<2>(x()));
        case Op::Sextb: return set(d.template extended<1>(x()));
        case Op::Sexth: return set(d.template extended<2>(x()));
        case Op::Xtrb: {
            const unsigned down = 24 - 8 * in.imm;
            const auto v = y();
            const auto r = d.template low<1>(down == 0 ? v : d.shift_right(v, d.constant(down)));
            d.set_gpr(in.x, r);
            return test(d.is(d.zero(r), false));
        }
        case Op::Ff1: return set(d.leading_zeros(x()));
        case Op::Brev: return set(d.reversed_bits(x()));

        case Op::And: return set(d.both_bits(x(), y()));
        case Op::Andn: return set(d.both_bits(x(), d.complement(y())));
        case Op::Andi: return set(d.both_bits(x(), number()));
        case Op::Or: return set(d.either_bit(x(), y()));
        case Op::Xor: return set(d.one_bit(x(), y()));
        case Op::Bseti: return set(d.either_bit(x(), d.constant(1u << in.imm)));
        case Op::Bclri: return set(d.both_bits(x(), d.constant(~(1u << in.imm))));
        case Op::Lsl: return set(d.shift_left(x(), amount(d, in)));
        case Op::Lsr: return set(d.shift_right(x(), amount(d, in)));
        case Op::Asr: return set(d.shift_algebraic(x(), amount(d, in)));
        case Op::Lsli: return set(d.shift_left(x(), number()));
        case Op::Lsri: return set(d.shift_right(x(), number()));
        case Op::Asri: return set(d.shift_algebraic(x(), number()));
        case Op::Rotli: return set(d.rotated(x(), in.imm));
        case Op::Lslc:
            return shift_into_condition(d, in, 31, [&](const auto& v) { return d.shift_left(v, d.constant(1)); });
        case Op::Lsrc:
            return shift_into_condition(d, in, 0, [&](const auto& v) { return d.shift_right(v, d.constant(1)); });
        case Op::Asrc:
            return shift_into_condition(d, in, 0, [&](const auto& v) { return d.shift_algebraic(v, d.constant(1)); });
        // 33 bits to the right, around through C
        case Op::Xsr:
            return shift_into_condition(d, in, 0, [&](const auto& v) {
                const auto high = d.shift_left(d.number(d.condition()), d.constant(31));
                return d.either_bit(high, d.shift_right(v, d.constant(1)));
            });

        case Op::Cmphs: return test(d.is(d.template less<false>(x(), y()), false));
        case Op::Cmplt: return test(d.template less<true>(x(), y()));
        case Op::Cmplti: return test(d.template less<true>(x(), number()));
        case Op::Cmpne: return test(d.is(d.equal(x(), y()), false));
        case Op::Cmpnei: return test(d.is(d.equal(x(), number()), false));
        case Op::Tst: return test(d.is(d.zero(d.both_bits(x(), y())), false));
        case Op::Btsti: return test(d.bit(x(), in.imm));
        case Op::Tstnbz: {  // no byte is zero
            const auto v = x();
            const auto there = [&](uint32_t mask) { return d.is(d.zero(d.both_bits(v, d.constant(mask))), false); };
            const auto low = d.both(there(0x000000FF), there(0x0000FF00));
            return test(d.both(low, d.both(there(0x00FF0000), there(0xFF000000))));
        }
        case Op::Decne: return decrement_and_test(d, in, [&](const auto& r) { return d.is(d.zero(r), false); });
        case Op::Decgt:
            return decrement_and_test(d, in, [&](const auto& r) { return d.template less<true>(d.constant(0), r); });
        case Op::Declt:
            return decrement_and_test(d, in, [&](const auto& r) { return d.template less<true>(r, d.constant(0)); });

        case Op::Ld: return load<4>(d, in);
        case Op::Ldh: return load<2>(d, in);
        case Op::Ldb: return load<1>(d, in);
        case Op::St: return store<4>(d, in);
        case Op::Sth: return store<2>(d, in);
        case Op::Stb: return store<1>(d, in);
        case Op::Ldm: return multiple<false>(d, kStackPointer, in.imm, register_list_words(in.imm));
        case Op::Stm: return multiple<true>(d, kStackPointer, in.imm, register_list_words(in.imm));
        case Op::Ldq: return multiple<false>(d, in.y, 4, 4);
        case Op::Stq: return multiple<true>(d, in.y, 4, 4);
        case Op::Lrw:
            if (const auto v = d.literal(in.imm); !d.stopped()) {
                d.set_gpr(in.x, v);
            }
            return true;

        case Op::Bt: d.branch(in, in.imm, d.condition()); return true;
        case Op::Bf: d.branch(in, in.imm, d.is(d.condition(), false)); return true;
        case Op::Br: d.jump(in, d.constant(in.imm)); return true;
        case Op::Bsr: return call(d, in, d.constant(in.imm));
        case Op::Jmp: d.jump(in, d.code_address(x())); return true;
        case Op::Jsr: return call(d, in, d.code_address(x()));
        case Op::Jmpi:
            if (const auto to = d.literal(in.imm); !d.stopped()) {
                d.jump(in, to);
            }
            return true;
        case Op::Jsri:
            if (const auto to = d.literal(in.imm); !d.stopped()) {
                return call(d, in, to);
            }
            return true;
        case Op::Dispatch: {
            const uint32_t table = (d.pc() & dispatch::kBlock) | in.imm;
            const auto count = d.gpr(dispatch::kCount);
            const auto entry =
                d.shift_left(d.template low<1>(d.gpr(dispatch::kIndex)), d.constant(dispatch::kEntryShift));
            const auto to = d.select(d.template less<true>(count, d.constant(0)),
                                     d.constant(table + dispatch::kCountedOut),
                                     d.add(d.constant(table), entry));
            d.set_gpr(dispatch::kCount, d.subtract(count, d.constant(1)));
            d.jump(in, to);
            return true;
        }

        case Op::Mfcr:
            d.privileged();
            if (!d.stopped()) {
                d.set_gpr(in.x, d.control_register(in.imm));
            }
            return true;
        case Op::Mtcr:
            d.privileged();
            if (!d.stopped()) {
                d.set_control_register(in.imm, x());
            }
            return true;
        case Op::Psrset: case Op::Psrclr:
            d.privileged();
            if (!d.stopped()) {
                d.change_flags(in.op == Op::Psrset, in.imm);
            }
            return true;
        case Op::Sync: return true;
        case Op::Idly4:  // it sets C (measured)
            d.set_condition(d.equal(d.constant(0), d.constant(0)));
            d.hold_interrupts();
            return true;

        case Op::Undecoded: case Op::Unsupported: case Op::Count_: case Op::Bkpt: case Op::Rte: case Op::Rfi:
        case Op::Stop: case Op::Wait: case Op::Doze: case Op::Trap: case Op::Loopt:
            return false;
    }
    return false;
}

}  // namespace sim::mcore
