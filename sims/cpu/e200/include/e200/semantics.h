// What instructions do, written once.
//
// perform() runs an instruction over a Domain, which decides what a value is: a number in the interpreter
// (interp.h), a node of the JIT's intermediate form (src/jit/build_ir.cpp), P-code for the decompiler (lift.h). The
// order of the statements is part of the meaning: an access may reach a device, or fault and leave what follows
// undone.
//
// A Value has 32 bits, a Flag is one, a Field is one of CR's eight: LT GT EQ SO. A domain has
//
//   gpr(n), lr(), ctr(), and set_gpr(n, v), ...
//   constant(number), pc()                       (pc: the instruction's own address)
//   add(a, b), subtract(a, b), step(a, number)
//   add(a, b, carry), subtract(a, b, no_borrow)  Sum; the second is a - b - 1 + no_borrow
//   carried(a, b, r), no_borrow(a, b)            of r = a + b, of a - b
//   sum_overflows(a, b, r), difference_overflows(a, b, r)
//   multiply(a, b), multiply_high<kSigned>(a, b), product_overflows(a, b)
//   divide<kSigned>(a, b), no_quotient<kSigned>(a, b)
//   both_bits, either_bit, one_bit(a, b)         and, or, xor
//   complement(a), extended<S>(a)                (its S low bytes, with their sign)
//   leading_zeros(a)
//   rotated_and_masked(a, n, mask)               left, by n modulo 32
//   shift_left(a, n), shift_right(a, n), shift_algebraic(a, n), lost_ones(a, n)     n: 0 to 63
//   select(flag, a, b)
//   known(bool), either(f, g), both(f, g), differ(f, g), is(f, bool)     flags
//   less<kSigned>(a, b), equal(a, b), zero(a)
//   carry(), set_carry(f), set_overflow(f)       XER's CA; OV, and SO with it
//   field(k), set_field(k, f)                    CR's
//   cr_bit(n), set_cr_bit(n, f)                  LT of CR0 is 0
//   compare<kSigned>(a, b), only_equal(f)        fields, their SO that of XER
//   status_field(), clear_status()               XER's SO, OV and CA, for mcrxr
//   condition(), set_condition(mask, v)          all of CR; mask has a bit for each field, CR0's the highest
//   whole(ea, bytes, write, alignment)           what follows is one access of `bytes`, aligned or else it faults
//   load<S>(ea), store<S>(ea, v)                 an access may stop the instruction: ask stopped() after it
//   load_algebraic(ea)                           2 bytes, with their sign
//   load_reversed<S>(ea), store_reversed<S>(ea, v)     little-endian
//   clear_line(ea)                               32 bytes
//   reserve(ea), store_conditional(ea, v)        (Flag: whether it stored)
//   spend(n)                                     cycles beyond the one that every instruction takes
//   branch(in, to, flag)                         if the flag is set; LR has been written
//   trap_if(flag)                                may stop
//   special(n), set_special(n, v), msr(), enable_interrupts(v)     may stop. MSR[EE] is that bit of v
//   floating<Spe>(a, b)                          SPEFSCR set by it
//   sign_cleared(a), sign_set(a), sign_changed(a)      of an SPE number
//   relation<Spe>(a, b)                          a Field: GT if it holds, and nothing else
//
// What is not here is not about values: sc, the returns from interrupts, wait, mtmsr and the TLB are each engine's own.
#pragma once

#include <cstdint>

#include "e200/cpu_state.h"
#include "e200/isa.h"
#include "e200/spe_functions.h"

namespace sim::e200 {

template <class Value, class Flag>
struct Sum {
    Value value;
    Flag carry;
};

// Whether perform() has the operation.
constexpr bool has_shared_semantics(Op op) {
    switch (op) {
        case Op::Addi: case Op::Addis: case Op::Addic: case Op::AddicRc: case Op::Subfic: case Op::Mulli:
        case Op::Add: case Op::Addc: case Op::Adde: case Op::Addme: case Op::Addze: case Op::Subf: case Op::Subfc:
        case Op::Subfe: case Op::Subfme: case Op::Subfze: case Op::Neg: case Op::Mullw: case Op::Mulhw:
        case Op::Mulhwu: case Op::Divw: case Op::Divwu: case Op::AndiRc: case Op::AndisRc: case Op::Ori:
        case Op::Oris: case Op::Xori: case Op::Xoris: case Op::And: case Op::Andc: case Op::Or: case Op::Orc:
        case Op::Xor: case Op::Nand: case Op::Nor: case Op::Eqv: case Op::Extsb: case Op::Extsh: case Op::Cntlzw:
        case Op::Rlwinm: case Op::Rlwnm: case Op::Rlwimi: case Op::Slw: case Op::Srw: case Op::Sraw: case Op::Srawi:
        case Op::Cmp: case Op::Cmpi: case Op::Cmpl: case Op::Cmpli: case Op::B: case Op::Bc: case Op::Bclr:
        case Op::Bcctr: case Op::Mcrf: case Op::Crand: case Op::Crandc: case Op::Creqv: case Op::Crnand:
        case Op::Crnor: case Op::Cror: case Op::Crorc: case Op::Crxor: case Op::Mfcr: case Op::Mtcrf: case Op::Mcrxr:
        case Op::Isel: case Op::Lbz: case Op::Lbzu: case Op::Lbzx: case Op::Lbzux: case Op::Lhz: case Op::Lhzu:
        case Op::Lhzx: case Op::Lhzux: case Op::Lha: case Op::Lhau: case Op::Lhax: case Op::Lhaux: case Op::Lwz:
        case Op::Lwzu: case Op::Lwzx: case Op::Lwzux: case Op::Stb: case Op::Stbu: case Op::Stbx: case Op::Stbux:
        case Op::Sth: case Op::Sthu: case Op::Sthx: case Op::Sthux: case Op::Stw: case Op::Stwu: case Op::Stwx:
        case Op::Stwux: case Op::Lhbrx: case Op::Lwbrx: case Op::Sthbrx: case Op::Stwbrx: case Op::Lmw:
        case Op::Stmw: case Op::Lwarx: case Op::StwcxRc: case Op::Tw: case Op::Twi: case Op::Mfspr: case Op::Mtspr:
        case Op::Mfmsr: case Op::Wrtee: case Op::Wrteei: case Op::Isync: case Op::Msync: case Op::Mbar:
        case Op::CacheNop: case Op::Dcbz: case Op::Efsadd: case Op::Efssub: case Op::Efsmul: case Op::Efsdiv:
        case Op::Efsabs: case Op::Efsnabs: case Op::Efsneg: case Op::Efscmpgt: case Op::Efscmplt: case Op::Efscmpeq:
        case Op::Efststgt: case Op::Efststlt: case Op::Efststeq: case Op::Efscfsi: case Op::Efscfui:
        case Op::Efscfsf: case Op::Efscfuf: case Op::Efsctsi: case Op::Efsctui: case Op::Efsctsiz: case Op::Efsctuiz:
        case Op::Efsctsf: case Op::Efsctuf:
            return true;
        case Op::Illegal: case Op::Count_: case Op::Sc: case Op::Wait: case Op::Mtmsr: case Op::Rfi: case Op::Rfci:
        case Op::Rfdi: case Op::Rfmci: case Op::Tlbwe: case Op::Tlbre: case Op::Tlbsx: case Op::Tlbivax:
        case Op::Tlbsync:
            return false;
    }
    return false;
}

// The ones from bit mb to bit me, counted from the top, around the end if mb > me.
constexpr uint32_t rotate_mask(unsigned mb, unsigned me) {
    const uint32_t from_mb = 0xFFFFFFFFu >> mb;
    const uint32_t to_me = 0xFFFFFFFFu << (31 - me);
    return mb <= me ? (from_mb & to_me) : (from_mb | to_me);
}

namespace semantics {

template <class D>
[[gnu::always_inline]] constexpr auto base(D& d, const Insn& in) {
    return in.a == 0 ? d.constant(0) : d.gpr(in.a);
}

template <class D>
[[gnu::always_inline]] constexpr void record(D& d, const Insn& in, const auto& r) {
    if (in.has(flag::kRc)) {
        d.set_field(0, d.template compare<true>(r, d.constant(0)));
    }
}

// The logical operations: from rS, which is where the others have rD, to rA.
template <class D>
[[gnu::always_inline]] constexpr bool logical(D& d, const Insn& in, const auto& r) {
    d.set_gpr(in.a, r);
    record(d, in, r);
    return true;
}

// The arithmetic ones. `overflow` is asked for only where it counts.
template <class D>
[[gnu::always_inline]] constexpr bool arithmetic(D& d, const Insn& in, const auto& r, const auto& overflow) {
    if (in.has(flag::kOe)) {
        d.set_overflow(overflow());
    }
    d.set_gpr(in.d, r);
    record(d, in, r);
    return true;
}

// rD = a + b, or a - b
template <bool kCarry, class D>
[[gnu::always_inline]] constexpr bool add(D& d, const Insn& in, const auto& a, const auto& b) {
    const auto r = d.add(a, b);
    if constexpr (kCarry) {
        d.set_carry(d.carried(a, b, r));
    }
    return arithmetic(d, in, r, [&] [[gnu::always_inline]] { return d.sum_overflows(a, b, r); });
}
template <bool kCarry, class D>
[[gnu::always_inline]] constexpr bool subtract(D& d, const Insn& in, const auto& a, const auto& b) {
    const auto r = d.subtract(a, b);
    if constexpr (kCarry) {
        d.set_carry(d.no_borrow(a, b));
    }
    return arithmetic(d, in, r, [&] [[gnu::always_inline]] { return d.difference_overflows(a, b, r); });
}
// The same with the carry of the last one
template <class D>
[[gnu::always_inline]] constexpr bool add_extended(D& d, const Insn& in, const auto& a, const auto& b) {
    const auto r = d.add(a, b, d.carry());
    d.set_carry(r.carry);
    return arithmetic(d, in, r.value, [&] [[gnu::always_inline]] { return d.sum_overflows(a, b, r.value); });
}
template <class D>
[[gnu::always_inline]] constexpr bool subtract_extended(D& d, const Insn& in, const auto& a, const auto& b) {
    const auto r = d.subtract(a, b, d.carry());
    d.set_carry(r.carry);
    return arithmetic(d, in, r.value, [&] [[gnu::always_inline]] { return d.difference_overflows(a, b, r.value); });
}

template <class D>
[[gnu::always_inline]] constexpr bool shift_algebraic(D& d, const Insn& in, const auto& n) {
    const auto v = d.gpr(in.d);
    d.set_carry(d.lost_ones(v, n));
    return logical(d, in, d.shift_algebraic(v, n));
}

// rA for the forms that update it, which have no r0-is-zero; written once the access has worked.
template <bool kIndexed, bool kUpdate, class D>
[[gnu::always_inline]] constexpr auto address(D& d, const Insn& in) {
    const auto from = kUpdate ? d.gpr(in.a) : base(d, in);
    if constexpr (kIndexed) {
        return d.add(from, d.gpr(in.b));
    } else {
        return d.step(from, uint32_t(in.imm));
    }
}
template <unsigned S, bool kIndexed, bool kUpdate, bool kAlgebraic = false, class D>
[[gnu::always_inline]] constexpr bool load(D& d, const Insn& in) {
    const auto ea = address<kIndexed, kUpdate>(d, in);
    const auto v = [&] [[gnu::always_inline]] {
        if constexpr (kAlgebraic) {
            static_assert(S == 2);
            return d.load_algebraic(ea);
        } else {
            return d.template load<S>(ea);
        }
    }();
    if (d.stopped()) {
        return true;
    }
    if constexpr (kUpdate) {
        d.set_gpr(in.a, ea);
    }
    d.set_gpr(in.d, v);
    return true;
}
template <unsigned S, bool kIndexed, bool kUpdate, class D>
[[gnu::always_inline]] constexpr bool store(D& d, const Insn& in) {
    const auto ea = address<kIndexed, kUpdate>(d, in);
    d.template store<S>(ea, d.gpr(in.d));
    if (d.stopped()) {
        return true;
    }
    if constexpr (kUpdate) {
        d.set_gpr(in.a, ea);
    }
    return true;
}
template <unsigned S, class D>
[[gnu::always_inline]] constexpr bool load_reversed(D& d, const Insn& in) {
    const auto v = d.template load_reversed<S>(address<true, false>(d, in));
    if (!d.stopped()) {
        d.set_gpr(in.d, v);
    }
    return true;
}

// rD to r31. A bus error in the middle leaves what was done before it.
template <bool kWrite, class D>
[[gnu::always_inline]] constexpr bool multiple(D& d, const Insn& in) {
    const unsigned count = 32u - in.d;
    const auto ea = address<false, false>(d, in);
    d.whole(ea, 4 * count, kWrite, 4);
    for (unsigned k = 0; k < count && !d.stopped(); ++k) {
        const auto at = d.step(ea, 4 * k);
        if constexpr (kWrite) {
            d.template store<4>(at, d.gpr(in.d + k));
        } else if (const auto v = d.template load<4>(at); !d.stopped()) {
            d.set_gpr(in.d + k, v);
        }
    }
    if (!d.stopped()) {
        d.spend(count - 1);
    }
    return true;
}

// BO says what is waited for: 0x10 no bit of CR, 0x08 the bit set (or clear), 0x04 no count, 0x02 CTR at zero (or not).
template <class D>
[[gnu::always_inline]] constexpr bool branch(D& d, const Insn& in) {
    const unsigned bo = in.op == Op::B ? 0x14u : in.d;
    const auto to = in.op == Op::Bclr    ? d.lr()
                    : in.op == Op::Bcctr ? d.ctr()
                                         : d.constant(in.has(flag::kAa) ? uint32_t(in.imm) : d.pc() + uint32_t(in.imm));
    const bool counts = (bo & 0x04) == 0 && in.op != Op::Bcctr;
    if (counts) {
        d.set_ctr(d.step(d.ctr(), ~0u));
    }
    if (in.has(flag::kLk)) {
        d.set_lr(d.constant(d.pc() + 4));
    }
    const auto counted = [&] [[gnu::always_inline]] { return d.is(d.zero(d.ctr()), (bo & 0x02) != 0); };
    const auto bit = [&] [[gnu::always_inline]] { return d.is(d.cr_bit(in.a), (bo & 0x08) != 0); };
    if ((bo & 0x10) != 0) {
        d.branch(in, to, counts ? counted() : d.known(true));
    } else {
        d.branch(in, to, counts ? d.both(counted(), bit()) : bit());
    }
    return true;
}

// TO says which relations trap; all of them is how an unconditional one is written.
template <class D>
[[gnu::always_inline]] constexpr bool trap(D& d, const Insn& in, const auto& b) {
    if (in.d == 0x1F) {
        d.trap_if(d.known(true));
        return true;
    }
    const auto a = d.gpr(in.a);
    auto f = d.known(false);
    const auto also = [&](unsigned bit, const auto& holds) {
        if ((in.d & bit) != 0) {
            f = d.either(f, holds());
        }
    };
    also(0x10, [&] { return d.template less<true>(a, b); });
    also(0x08, [&] { return d.template less<true>(b, a); });
    also(0x04, [&] { return d.equal(a, b); });
    also(0x02, [&] { return d.template less<false>(a, b); });
    also(0x01, [&] { return d.template less<false>(b, a); });
    d.trap_if(f);
    return true;
}

}  // namespace semantics

// For an operation has_shared_semantics() names; false for any other, and nothing is done. An instruction that faults
// or traps is stopped() after it, and the domain has done with it what there is to do.
template <class D>
[[gnu::always_inline]] constexpr bool perform(D& d, const Insn& in) {
    using namespace semantics;
    const auto imm = uint32_t(in.imm);
    const auto set = [&] [[gnu::always_inline]] (const auto& v) {
        d.set_gpr(in.d, v);
        return true;
    };
    const auto cr = [&] [[gnu::always_inline]] (const auto& f) {
        d.set_cr_bit(in.d, f);
        return true;
    };
    const auto field = [&] [[gnu::always_inline]] (const auto& f) {
        d.set_field(in.d / 4u, f);
        return true;
    };
    switch (in.op) {
        case Op::Addi: return set(d.step(base(d, in), imm));
        case Op::Addis: return set(d.step(base(d, in), imm << 16));
        case Op::Addic: case Op::AddicRc: {
            const auto a = d.gpr(in.a);
            const auto r = d.step(a, imm);
            d.set_carry(d.carried(a, d.constant(imm), r));
            d.set_gpr(in.d, r);
            if (in.op == Op::AddicRc) {
                d.set_field(0, d.template compare<true>(r, d.constant(0)));
            }
            return true;
        }
        case Op::Subfic: return subtract<true>(d, in, d.constant(imm), d.gpr(in.a));
        case Op::Mulli: return set(d.multiply(d.gpr(in.a), d.constant(imm)));
        case Op::Add: return add<false>(d, in, d.gpr(in.a), d.gpr(in.b));
        case Op::Addc: return add<true>(d, in, d.gpr(in.a), d.gpr(in.b));
        case Op::Adde: return add_extended(d, in, d.gpr(in.a), d.gpr(in.b));
        case Op::Addme: return add_extended(d, in, d.gpr(in.a), d.constant(~0u));
        case Op::Addze: return add_extended(d, in, d.gpr(in.a), d.constant(0));
        case Op::Subf: return subtract<false>(d, in, d.gpr(in.b), d.gpr(in.a));
        case Op::Subfc: return subtract<true>(d, in, d.gpr(in.b), d.gpr(in.a));
        case Op::Subfe: return subtract_extended(d, in, d.gpr(in.b), d.gpr(in.a));
        case Op::Subfme: return subtract_extended(d, in, d.constant(~0u), d.gpr(in.a));
        case Op::Subfze: return subtract_extended(d, in, d.constant(0), d.gpr(in.a));
        case Op::Neg: return subtract<false>(d, in, d.constant(0), d.gpr(in.a));
        case Op::Mullw: {
            const auto a = d.gpr(in.a);
            const auto b = d.gpr(in.b);
            return arithmetic(d, in, d.multiply(a, b),
                              [&] [[gnu::always_inline]] { return d.product_overflows(a, b); });
        }
        case Op::Mulhw: return arithmetic(d, in, d.template multiply_high<true>(d.gpr(in.a), d.gpr(in.b)),
                                          [&] { return d.known(false); });
        case Op::Mulhwu: return arithmetic(d, in, d.template multiply_high<false>(d.gpr(in.a), d.gpr(in.b)),
                                           [&] { return d.known(false); });
        case Op::Divw: {
            const auto a = d.gpr(in.a);
            const auto b = d.gpr(in.b);
            return arithmetic(d, in, d.template divide<true>(a, b), [&] { return d.template no_quotient<true>(a, b); });
        }
        case Op::Divwu: {
            const auto a = d.gpr(in.a);
            const auto b = d.gpr(in.b);
            return arithmetic(d, in, d.template divide<false>(a, b),
                              [&] { return d.template no_quotient<false>(a, b); });
        }

        case Op::AndiRc: case Op::AndisRc: {
            const auto r = d.both_bits(d.gpr(in.d), d.constant(in.op == Op::AndisRc ? imm << 16 : imm));
            d.set_gpr(in.a, r);
            d.set_field(0, d.template compare<true>(r, d.constant(0)));
            return true;
        }
        case Op::Ori: d.set_gpr(in.a, d.either_bit(d.gpr(in.d), d.constant(imm))); return true;
        case Op::Oris: d.set_gpr(in.a, d.either_bit(d.gpr(in.d), d.constant(imm << 16))); return true;
        case Op::Xori: d.set_gpr(in.a, d.one_bit(d.gpr(in.d), d.constant(imm))); return true;
        case Op::Xoris: d.set_gpr(in.a, d.one_bit(d.gpr(in.d), d.constant(imm << 16))); return true;
        case Op::And: return logical(d, in, d.both_bits(d.gpr(in.d), d.gpr(in.b)));
        case Op::Andc: return logical(d, in, d.both_bits(d.gpr(in.d), d.complement(d.gpr(in.b))));
        case Op::Or: return logical(d, in, d.either_bit(d.gpr(in.d), d.gpr(in.b)));
        case Op::Orc: return logical(d, in, d.either_bit(d.gpr(in.d), d.complement(d.gpr(in.b))));
        case Op::Xor: return logical(d, in, d.one_bit(d.gpr(in.d), d.gpr(in.b)));
        case Op::Nand: return logical(d, in, d.complement(d.both_bits(d.gpr(in.d), d.gpr(in.b))));
        case Op::Nor: return logical(d, in, d.complement(d.either_bit(d.gpr(in.d), d.gpr(in.b))));
        case Op::Eqv: return logical(d, in, d.complement(d.one_bit(d.gpr(in.d), d.gpr(in.b))));
        case Op::Extsb: return logical(d, in, d.template extended<1>(d.gpr(in.d)));
        case Op::Extsh: return logical(d, in, d.template extended<2>(d.gpr(in.d)));
        case Op::Cntlzw: return logical(d, in, d.leading_zeros(d.gpr(in.d)));

        case Op::Rlwinm:
            return logical(d, in, d.rotated_and_masked(d.gpr(in.d), d.constant(in.b), rotate_mask(in.c, in.e)));
        case Op::Rlwnm: return logical(d, in, d.rotated_and_masked(d.gpr(in.d), d.gpr(in.b), rotate_mask(in.c, in.e)));
        case Op::Rlwimi: {
            const uint32_t mask = rotate_mask(in.c, in.e);
            const auto kept = d.both_bits(d.gpr(in.a), d.constant(~mask));
            return logical(d, in, d.either_bit(kept, d.rotated_and_masked(d.gpr(in.d), d.constant(in.b), mask)));
        }
        case Op::Slw: return logical(d, in, d.shift_left(d.gpr(in.d), d.both_bits(d.gpr(in.b), d.constant(63))));
        case Op::Srw: return logical(d, in, d.shift_right(d.gpr(in.d), d.both_bits(d.gpr(in.b), d.constant(63))));
        case Op::Sraw: return shift_algebraic(d, in, d.both_bits(d.gpr(in.b), d.constant(63)));
        case Op::Srawi: return shift_algebraic(d, in, d.constant(in.b));

        case Op::Cmp: return field(d.template compare<true>(d.gpr(in.a), d.gpr(in.b)));
        case Op::Cmpi: return field(d.template compare<true>(d.gpr(in.a), d.constant(imm)));
        case Op::Cmpl: return field(d.template compare<false>(d.gpr(in.a), d.gpr(in.b)));
        case Op::Cmpli: return field(d.template compare<false>(d.gpr(in.a), d.constant(imm)));

        case Op::B: case Op::Bc: case Op::Bclr: case Op::Bcctr: return branch(d, in);

        case Op::Mcrf: return field(d.field(in.a / 4u));
        case Op::Crand: return cr(d.both(d.cr_bit(in.a), d.cr_bit(in.b)));
        case Op::Crandc: return cr(d.both(d.cr_bit(in.a), d.is(d.cr_bit(in.b), false)));
        case Op::Creqv: return cr(d.is(d.differ(d.cr_bit(in.a), d.cr_bit(in.b)), false));
        case Op::Crnand: return cr(d.is(d.both(d.cr_bit(in.a), d.cr_bit(in.b)), false));
        case Op::Crnor: return cr(d.is(d.either(d.cr_bit(in.a), d.cr_bit(in.b)), false));
        case Op::Cror: return cr(d.either(d.cr_bit(in.a), d.cr_bit(in.b)));
        case Op::Crorc: return cr(d.either(d.cr_bit(in.a), d.is(d.cr_bit(in.b), false)));
        case Op::Crxor: return cr(d.differ(d.cr_bit(in.a), d.cr_bit(in.b)));
        case Op::Mfcr: return set(d.condition());
        case Op::Mtcrf: d.set_condition(imm, d.gpr(in.d)); return true;
        case Op::Mcrxr:
            field(d.status_field());
            d.clear_status();
            return true;
        case Op::Isel: return set(d.select(d.cr_bit(in.c), base(d, in), d.gpr(in.b)));

        case Op::Lbz: return load<1, false, false>(d, in);
        case Op::Lbzu: return load<1, false, true>(d, in);
        case Op::Lbzx: return load<1, true, false>(d, in);
        case Op::Lbzux: return load<1, true, true>(d, in);
        case Op::Lhz: return load<2, false, false>(d, in);
        case Op::Lhzu: return load<2, false, true>(d, in);
        case Op::Lhzx: return load<2, true, false>(d, in);
        case Op::Lhzux: return load<2, true, true>(d, in);
        case Op::Lha: return load<2, false, false, true>(d, in);
        case Op::Lhau: return load<2, false, true, true>(d, in);
        case Op::Lhax: return load<2, true, false, true>(d, in);
        case Op::Lhaux: return load<2, true, true, true>(d, in);
        case Op::Lwz: return load<4, false, false>(d, in);
        case Op::Lwzu: return load<4, false, true>(d, in);
        case Op::Lwzx: return load<4, true, false>(d, in);
        case Op::Lwzux: return load<4, true, true>(d, in);
        case Op::Stb: return store<1, false, false>(d, in);
        case Op::Stbu: return store<1, false, true>(d, in);
        case Op::Stbx: return store<1, true, false>(d, in);
        case Op::Stbux: return store<1, true, true>(d, in);
        case Op::Sth: return store<2, false, false>(d, in);
        case Op::Sthu: return store<2, false, true>(d, in);
        case Op::Sthx: return store<2, true, false>(d, in);
        case Op::Sthux: return store<2, true, true>(d, in);
        case Op::Stw: return store<4, false, false>(d, in);
        case Op::Stwu: return store<4, false, true>(d, in);
        case Op::Stwx: return store<4, true, false>(d, in);
        case Op::Stwux: return store<4, true, true>(d, in);
        case Op::Lhbrx: return load_reversed<2>(d, in);
        case Op::Lwbrx: return load_reversed<4>(d, in);
        case Op::Sthbrx: d.template store_reversed<2>(address<true, false>(d, in), d.gpr(in.d)); return true;
        case Op::Stwbrx: d.template store_reversed<4>(address<true, false>(d, in), d.gpr(in.d)); return true;
        case Op::Lmw: return multiple<false>(d, in);
        case Op::Stmw: return multiple<true>(d, in);
        case Op::Lwarx: {
            const auto ea = address<true, false>(d, in);
            d.whole(ea, 4, false, 4);
            if (d.stopped()) {
                return true;
            }
            if (const auto v = d.template load<4>(ea); !d.stopped()) {
                d.set_gpr(in.d, v);
                d.reserve(ea);
            }
            return true;
        }
        case Op::StwcxRc: {
            const auto ea = address<true, false>(d, in);
            d.whole(ea, 4, true, 4);
            if (d.stopped()) {
                return true;
            }
            if (const auto done = d.store_conditional(ea, d.gpr(in.d)); !d.stopped()) {
                d.set_field(0, d.only_equal(done));
            }
            return true;
        }
        case Op::Dcbz: d.clear_line(d.both_bits(address<true, false>(d, in), d.constant(~31u))); return true;
        case Op::CacheNop: case Op::Msync: case Op::Mbar: case Op::Isync: return true;

        case Op::Tw: return trap(d, in, d.gpr(in.b));
        case Op::Twi: return trap(d, in, d.constant(imm));
        case Op::Mfspr:
            if (const auto v = d.special(in.spr); !d.stopped()) {
                d.set_gpr(in.d, v);
            }
            return true;
        case Op::Mtspr: d.set_special(in.spr, d.gpr(in.d)); return true;
        case Op::Mfmsr:
            if (const auto v = d.msr(); !d.stopped()) {
                d.set_gpr(in.d, v);
            }
            return true;
        case Op::Wrtee: d.enable_interrupts(d.gpr(in.d)); return true;
        case Op::Wrteei: d.enable_interrupts(d.constant(in.imm != 0 ? kMsrEe : 0)); return true;

        case Op::Efsadd: return set(d.template floating<Spe::Add>(d.gpr(in.a), d.gpr(in.b)));
        case Op::Efssub: return set(d.template floating<Spe::Sub>(d.gpr(in.a), d.gpr(in.b)));
        case Op::Efsmul: return set(d.template floating<Spe::Mul>(d.gpr(in.a), d.gpr(in.b)));
        case Op::Efsdiv: return set(d.template floating<Spe::Div>(d.gpr(in.a), d.gpr(in.b)));
        case Op::Efsabs: return set(d.sign_cleared(d.gpr(in.a)));
        case Op::Efsnabs: return set(d.sign_set(d.gpr(in.a)));
        case Op::Efsneg: return set(d.sign_changed(d.gpr(in.a)));
        case Op::Efscmpgt: return field(d.template relation<Spe::CmpGt>(d.gpr(in.a), d.gpr(in.b)));
        case Op::Efscmplt: return field(d.template relation<Spe::CmpLt>(d.gpr(in.a), d.gpr(in.b)));
        case Op::Efscmpeq: return field(d.template relation<Spe::CmpEq>(d.gpr(in.a), d.gpr(in.b)));
        case Op::Efststgt: return field(d.template relation<Spe::TstGt>(d.gpr(in.a), d.gpr(in.b)));
        case Op::Efststlt: return field(d.template relation<Spe::TstLt>(d.gpr(in.a), d.gpr(in.b)));
        case Op::Efststeq: return field(d.template relation<Spe::TstEq>(d.gpr(in.a), d.gpr(in.b)));
        // (a conversion's operand is rB, and the functions' unary ones have it second)
        case Op::Efscfsi: return set(d.template floating<Spe::Cfsi>(d.gpr(in.b), d.gpr(in.b)));
        case Op::Efscfui: return set(d.template floating<Spe::Cfui>(d.gpr(in.b), d.gpr(in.b)));
        case Op::Efscfsf: return set(d.template floating<Spe::Cfsf>(d.gpr(in.b), d.gpr(in.b)));
        case Op::Efscfuf: return set(d.template floating<Spe::Cfuf>(d.gpr(in.b), d.gpr(in.b)));
        case Op::Efsctsi: return set(d.template floating<Spe::Ctsi>(d.gpr(in.b), d.gpr(in.b)));
        case Op::Efsctui: return set(d.template floating<Spe::Ctui>(d.gpr(in.b), d.gpr(in.b)));
        case Op::Efsctsiz: return set(d.template floating<Spe::Ctsiz>(d.gpr(in.b), d.gpr(in.b)));
        case Op::Efsctuiz: return set(d.template floating<Spe::Ctuiz>(d.gpr(in.b), d.gpr(in.b)));
        case Op::Efsctsf: return set(d.template floating<Spe::Ctsf>(d.gpr(in.b), d.gpr(in.b)));
        case Op::Efsctuf: return set(d.template floating<Spe::Ctuf>(d.gpr(in.b), d.gpr(in.b)));

        case Op::Illegal: case Op::Count_: case Op::Sc: case Op::Wait: case Op::Mtmsr: case Op::Rfi: case Op::Rfci:
        case Op::Rfdi: case Op::Rfmci: case Op::Tlbwe: case Op::Tlbre: case Op::Tlbsx: case Op::Tlbivax:
        case Op::Tlbsync:
            return false;
    }
    return false;
}

}  // namespace sim::e200
