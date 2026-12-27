// The domain in which a value is a P-code varnode (semantics.h): what an instruction is to the decompiler.
//
// The general registers are side by side, big-endian as memory is, so that r3 and r4 together are one for a long
// long.
// CR's bits and XER's SO, OV and CA are registers of their own, one byte each.
//
// A return is a blr. A bctr is a jump by a table, for Ghidra to find; a blrl or bctrl calls through a pointer, and so
// does an sc, through one that the number in r0 gives, for a kernel's clobber what a call does. What is
// the machine's (SPRs, the MSR, the TLB, reservations, traps) are user operations.
//
// Floating point is IEEE's here. The SPE's own answers to overflow, NaN and the like are not told, nor SPEFSCR's flags.
#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <utility>

#include "common/pcode.h"
#include "e200/isa.h"
#include "e200/semantics.h"

namespace sim::e200 {

// The register space.
namespace pcode_register {
inline constexpr uint32_t kLr = 0x80, kCtr = 0x84, kPc = 0x88, kSo = 0x90, kOv = 0x91, kCa = 0x92, kCr = 0xA0;
inline constexpr uint32_t kEnd = 0xC0;
constexpr pcode::Varnode word(uint32_t offset) {
    return {pcode::Space::Register, 4, offset};
}
constexpr pcode::Varnode gpr(unsigned n) {
    return word(4 * n);
}
constexpr pcode::Varnode flag(uint32_t offset) {
    return {pcode::Space::Register, 1, offset};
}
}  // namespace pcode_register

// The user operations, by the numbers language.h gives names to.
enum class UserOp : uint8_t {
    ReadSpr, WriteSpr, ReadMsr, WriteMsr, EnableInterrupts, DisableInterrupts, RestoreInterrupts, SystemCall, Trap,
    Wait, Reserve, StoreConditional, ClearCacheLine, SwapBytes2, SwapBytes4, WriteTlb, ReadTlb, SearchTlb,
    InvalidateTlb, FromSignedFraction, FromUnsignedFraction, ToSignedFraction, ToUnsignedFraction, Count_,
};

struct PcodeDomain {
    using Varnode = pcode::Varnode;
    using OpCode = pcode::OpCode;
    using LongSum = Sum<Varnode, Varnode>;
    struct Field {
        Varnode lt, gt, eq, so;
    };

    pcode::Block& out;
    uint32_t at;  // the instruction's address

    static constexpr bool stopped() { return false; }
    static constexpr void spend(uint32_t) {}

    // ---------------------------------------------------------------------------------- registers
    // Copied: what is read stays what it was when the register is written.
    constexpr Varnode copy(Varnode v) { return out.make(OpCode::Copy, v.size, {v}); }
    constexpr void set(Varnode to, Varnode v) { out.add(OpCode::Copy, to, {v}); }
    constexpr uint32_t pc() const { return at; }
    constexpr Varnode gpr(unsigned n) { return copy(pcode_register::gpr(n)); }
    constexpr Varnode lr() { return copy(pcode_register::word(pcode_register::kLr)); }
    constexpr Varnode ctr() { return copy(pcode_register::word(pcode_register::kCtr)); }
    constexpr void set_gpr(unsigned n, Varnode v) { set(pcode_register::gpr(n), v); }
    constexpr void set_lr(Varnode v) { set(pcode_register::word(pcode_register::kLr), v); }
    constexpr void set_ctr(Varnode v) { set(pcode_register::word(pcode_register::kCtr), v); }

    // ---------------------------------------------------------------------------------- arithmetic
    static constexpr Varnode constant(uint32_t v) { return pcode::constant(v, 4); }
    constexpr Varnode word(OpCode code, Varnode a, Varnode b) { return out.make(code, 4, {a, b}); }
    constexpr Varnode test(OpCode code, Varnode a, Varnode b) { return out.make(code, 1, {a, b}); }
    constexpr Varnode number(Varnode flag) { return out.make(OpCode::IntZext, 4, {flag}); }

    constexpr Varnode add(Varnode a, Varnode b) { return word(OpCode::IntAdd, a, b); }
    constexpr Varnode subtract(Varnode a, Varnode b) { return word(OpCode::IntSub, a, b); }
    constexpr Varnode step(Varnode a, uint32_t by) {
        return a.is_const() ? constant(a.offset + by) : by == 0 ? a : add(a, constant(by));
    }
    constexpr LongSum add(Varnode a, Varnode b, Varnode carry) {
        const Varnode first = add(a, b);
        const Varnode more = number(carry);
        const Varnode over = either(test(OpCode::IntCarry, a, b), test(OpCode::IntCarry, first, more));
        return {add(first, more), over};
    }
    constexpr LongSum subtract(Varnode a, Varnode b, Varnode no_borrow) {
        const Varnode first = subtract(a, b);
        const Varnode left = both(equal(a, b), no_borrow);
        const Varnode none = either(test(OpCode::IntLess, b, a), left);
        return {subtract(first, number(is(no_borrow, false))), none};
    }
    constexpr Varnode carried(Varnode a, Varnode b, Varnode) { return test(OpCode::IntCarry, a, b); }
    constexpr Varnode no_borrow(Varnode a, Varnode b) { return is(test(OpCode::IntLess, a, b), false); }
    constexpr Varnode negative(Varnode v) { return test(OpCode::IntSLess, v, constant(0)); }
    constexpr Varnode sum_overflows(Varnode a, Varnode b, Varnode r) {
        const Varnode changed = one_bit(a, r);
        return negative(both_bits(changed, one_bit(b, r)));
    }
    constexpr Varnode difference_overflows(Varnode a, Varnode b, Varnode r) {
        const Varnode changed = one_bit(a, r);
        return negative(both_bits(changed, one_bit(a, b)));
    }
    constexpr Varnode multiply(Varnode a, Varnode b) { return word(OpCode::IntMult, a, b); }
    template <bool kSigned>
    constexpr Varnode product(Varnode a, Varnode b) {
        constexpr OpCode kExtend = kSigned ? OpCode::IntSext : OpCode::IntZext;
        const Varnode wide = out.make(kExtend, 8, {a});
        return out.make(OpCode::IntMult, 8, {wide, out.make(kExtend, 8, {b})});
    }
    constexpr Varnode part(Varnode v, uint8_t size, uint32_t from) {
        return out.make(OpCode::SubPiece, size, {v, constant(from)});
    }
    template <bool kSigned>
    constexpr Varnode multiply_high(Varnode a, Varnode b) { return part(product<kSigned>(a, b), 4, 4); }
    constexpr Varnode product_overflows(Varnode a, Varnode b) {
        const Varnode wide = product<true>(a, b);
        return test(OpCode::IntNotEqual, wide, out.make(OpCode::IntSext, 8, {part(wide, 4, 0)}));
    }
    // (without a quotient not what the interpreter has: the manual leaves it undefined)
    template <bool kSigned>
    constexpr Varnode divide(Varnode a, Varnode b) { return word(kSigned ? OpCode::IntSDiv : OpCode::IntDiv, a, b); }
    template <bool kSigned>
    constexpr Varnode no_quotient(Varnode a, Varnode b) {
        const Varnode none = zero(b);
        return !kSigned ? none : either(none, both(equal(a, constant(0x80000000)), equal(b, constant(~0u))));
    }
    constexpr Varnode both_bits(Varnode a, Varnode b) { return word(OpCode::IntAnd, a, b); }
    constexpr Varnode either_bit(Varnode a, Varnode b) {
        return register_of(a) != Varnode{} && register_of(a) == register_of(b) ? a : word(OpCode::IntOr, a, b);
    }
    // What `v` is a copy of: `or rA,rS,rS` is how a register is copied.
    constexpr Varnode register_of(Varnode v) const {
        for (const pcode::Op& op : out.ops()) {
            if (op.out == v && op.code == OpCode::Copy) {
                return op.in[0];
            }
        }
        return {};
    }
    constexpr Varnode one_bit(Varnode a, Varnode b) { return word(OpCode::IntXor, a, b); }
    constexpr Varnode complement(Varnode a) { return out.make(OpCode::IntNegate, 4, {a}); }
    template <unsigned S>
    constexpr Varnode extended(Varnode a) { return out.make(OpCode::IntSext, 4, {part(a, S, 0)}); }
    constexpr Varnode leading_zeros(Varnode a) { return out.make(OpCode::LzCount, 4, {a}); }

    // As the shift and the mask that a program means by it, where it is only that.
    constexpr Varnode rotated_and_masked(Varnode a, Varnode amount, uint32_t mask) {
        if (!amount.is_const()) {
            const Varnode n = both_bits(amount, constant(31));
            const Varnode left = shift_left(a, n);
            return masked(either_bit(left, shift_right(a, subtract(constant(32), n))), mask, ~0u);
        }
        const uint32_t n = amount.offset & 31;
        if (n == 0) {
            return masked(a, mask, ~0u);
        }
        const uint32_t moved = ~0u << n;  // the bits that a shift to the left can give
        const auto left = [&] { return shift_left(a, constant(n)); };
        const auto right = [&] { return shift_right(a, constant(32 - n)); };
        if ((mask & ~moved) == 0) {
            return masked(left(), mask, moved);
        }
        if ((mask & moved) == 0) {
            return masked(right(), mask, ~moved);
        }
        const Varnode high = left();
        return masked(either_bit(high, right()), mask, ~0u);
    }
    constexpr Varnode masked(Varnode v, uint32_t mask, uint32_t can_be_set) {
        return (can_be_set & ~mask) == 0 ? v : both_bits(v, constant(mask));
    }
    constexpr Varnode shift_left(Varnode a, Varnode n) { return word(OpCode::IntLeft, a, n); }
    constexpr Varnode shift_right(Varnode a, Varnode n) { return word(OpCode::IntRight, a, n); }
    constexpr Varnode shift_algebraic(Varnode a, Varnode n) { return word(OpCode::IntSRight, a, n); }
    constexpr Varnode lost_ones(Varnode a, Varnode n) {
        if (n.is_const()) {
            return n.offset == 0 ? known(false)
                                 : both(negative(a), is(zero(both_bits(a, constant((1u << n.offset) - 1))), false));
        }
        const Varnode back = shift_left(shift_algebraic(a, n), n);
        return both(negative(a), is(equal(back, a), false));
    }
    // One of two, by a jump inside the instruction.
    constexpr Varnode select(Varnode f, Varnode a, Varnode b) {
        const Varnode r = out.temporary(4);
        set(r, a);
        out.add(OpCode::CBranch, {}, {constant(2), f});
        set(r, b);
        return r;
    }

    // ---------------------------------------------------------------------------------- flags
    static constexpr Varnode known(bool f) { return pcode::constant(f ? 1 : 0, 1); }
    constexpr Varnode either(Varnode f, Varnode g) { return test(OpCode::BoolOr, f, g); }
    constexpr Varnode both(Varnode f, Varnode g) { return test(OpCode::BoolAnd, f, g); }
    constexpr Varnode differ(Varnode f, Varnode g) { return f == g ? known(false) : test(OpCode::BoolXor, f, g); }
    constexpr Varnode is(Varnode f, bool what) { return what ? f : out.make(OpCode::BoolNegate, 1, {f}); }
    template <bool kSigned>
    constexpr Varnode less(Varnode a, Varnode b) { return test(kSigned ? OpCode::IntSLess : OpCode::IntLess, a, b); }
    constexpr Varnode equal(Varnode a, Varnode b) { return test(OpCode::IntEqual, a, b); }
    constexpr Varnode zero(Varnode a) { return equal(a, constant(0)); }
    static constexpr Varnode kSo = pcode_register::flag(pcode_register::kSo);
    static constexpr Varnode kOv = pcode_register::flag(pcode_register::kOv);
    static constexpr Varnode kCa = pcode_register::flag(pcode_register::kCa);
    static constexpr Varnode carry() { return kCa; }
    constexpr void set_carry(Varnode f) { set(kCa, f); }
    constexpr void set_overflow(Varnode f) {
        set(kOv, f);
        set(kSo, either(kSo, f));
    }

    // ---------------------------------------------------------------------------------- CR
    static constexpr Varnode cr_bit(unsigned n) { return pcode_register::flag(pcode_register::kCr + n); }
    constexpr void set_cr_bit(unsigned n, Varnode f) { set(cr_bit(n), f); }
    static constexpr Field field(unsigned k) {
        return {cr_bit(4 * k), cr_bit(4 * k + 1), cr_bit(4 * k + 2), cr_bit(4 * k + 3)};
    }
    constexpr void set_field(unsigned k, const Field& f) {
        set_cr_bit(4 * k, f.lt);
        set_cr_bit(4 * k + 1, f.gt);
        set_cr_bit(4 * k + 2, f.eq);
        set_cr_bit(4 * k + 3, f.so);
    }
    template <bool kSigned>
    constexpr Field compare(Varnode a, Varnode b) {
        const Varnode lt = less<kSigned>(a, b);
        const Varnode gt = less<kSigned>(b, a);
        return {lt, gt, equal(a, b), kSo};
    }
    static constexpr Field only_equal(Varnode f) { return {known(false), known(false), f, kSo}; }
    static constexpr Field status_field() { return {kSo, kOv, kCa, known(false)}; }
    constexpr void clear_status() {
        for (const Varnode& f : {kSo, kOv, kCa}) {
            set(f, known(false));
        }
    }
    // (`!= 0`: a flag that the function was given is a whole byte to the decompiler, which must know of one bit only)
    constexpr Varnode condition() {
        Varnode all = constant(0);
        for (unsigned n = 0; n < 32; ++n) {
            const Varnode bit = number(out.make(OpCode::IntNotEqual, 1, {cr_bit(n), known(false)}));
            const Varnode there = n == 31 ? bit : shift_left(bit, constant(31 - n));
            all = n == 0 ? there : either_bit(all, there);
        }
        return all;
    }
    constexpr void set_condition(uint32_t fields, Varnode v) {
        for (unsigned n = 0; n < 32; ++n) {
            if ((fields & (0x80u >> (n / 4))) != 0) {
                out.add(OpCode::IntNotEqual, cr_bit(n), {both_bits(v, constant(0x80000000u >> n)), constant(0)});
            }
        }
    }

    // ---------------------------------------------------------------------------------- memory
    static constexpr Varnode ram(uint32_t address, uint8_t size) { return {pcode::Space::Ram, size, address}; }
    static constexpr void whole(Varnode, uint32_t, bool, uint32_t) {}
    constexpr Varnode read(Varnode ea, uint8_t size) {
        return ea.is_const() ? copy(ram(ea.offset, size)) : out.make(OpCode::Load, size, {ea});
    }
    template <unsigned S>
    constexpr Varnode load(Varnode ea) {
        const Varnode v = read(ea, S);
        return S == 4 ? v : number(v);
    }
    constexpr Varnode load_algebraic(Varnode ea) { return out.make(OpCode::IntSext, 4, {read(ea, 2)}); }
    template <unsigned S>
    constexpr void store(Varnode ea, Varnode v) {
        const Varnode value = S == 4 ? v : part(v, S, 0);
        if (ea.is_const()) {
            set(ram(ea.offset, S), value);
        } else {
            out.add(OpCode::Store, {}, {ea, value});
        }
    }
    template <unsigned S>
    constexpr Varnode swapped(Varnode v) { return user(S == 4 ? UserOp::SwapBytes4 : UserOp::SwapBytes2, 4, {v}); }
    template <unsigned S>
    constexpr Varnode load_reversed(Varnode ea) { return swapped<S>(load<S>(ea)); }
    template <unsigned S>
    constexpr void store_reversed(Varnode ea, Varnode v) { store<S>(ea, swapped<S>(v)); }
    constexpr void clear_line(Varnode ea) { tell(UserOp::ClearCacheLine, {ea}); }
    constexpr void reserve(Varnode ea) { tell(UserOp::Reserve, {ea}); }
    constexpr Varnode store_conditional(Varnode ea, Varnode v) { return user(UserOp::StoreConditional, 1, {ea, v}); }

    // ---------------------------------------------------------------------------------- the machine
    static constexpr Varnode number_of(UserOp what) { return constant(uint32_t(what)); }
    constexpr void tell(UserOp what, std::initializer_list<Varnode> with = {}) { other(what, {}, with); }
    constexpr Varnode user(UserOp what, uint8_t size, std::initializer_list<Varnode> with = {}) {
        const Varnode r = out.temporary(size);
        other(what, r, with);
        return r;
    }
    constexpr void other(UserOp what, Varnode r, std::initializer_list<Varnode> with) {
        const Varnode* const in = with.begin();
        switch (with.size()) {
            case 0: out.add(OpCode::CallOther, r, {number_of(what)}); return;
            case 1: out.add(OpCode::CallOther, r, {number_of(what), in[0]}); return;
            default: out.add(OpCode::CallOther, r, {number_of(what), in[0], in[1]}); return;
        }
    }
    constexpr Varnode special(uint16_t n) {
        return n == spr::kLr ? lr() : n == spr::kCtr ? ctr() : user(UserOp::ReadSpr, 4, {constant(n)});
    }
    constexpr void set_special(uint16_t n, Varnode v) {
        if (n == spr::kLr) {
            set_lr(v);
        } else if (n == spr::kCtr) {
            set_ctr(v);
        } else {
            if (n == spr::kXer) {
                for (const auto& [f, mask] : {std::pair{kSo, kXerSo}, {kOv, kXerOv}, {kCa, kXerCa}}) {
                    out.add(OpCode::IntNotEqual, f, {both_bits(v, constant(mask)), constant(0)});
                }
            }
            tell(UserOp::WriteSpr, {constant(n), v});
        }
    }
    constexpr Varnode msr() { return user(UserOp::ReadMsr, 4); }
    constexpr void enable_interrupts(Varnode v) {
        if (v.is_const()) {
            tell((v.offset & kMsrEe) != 0 ? UserOp::EnableInterrupts : UserOp::DisableInterrupts);
        } else {
            tell(UserOp::RestoreInterrupts, {v});
        }
    }

    // ---------------------------------------------------------------------------------- control
    constexpr void unless(Varnode f) { out.add(OpCode::CBranch, {}, {ram(at + 4, 1), is(f, false)}); }
    constexpr void branch(const Insn& in, Varnode to, Varnode f) {
        const bool always = f.is_const();
        const bool links = in.has(flag::kLk);
        if (links && to.is_const() && to.offset == at + 4) {
            return;  // how a program finds out where it is
        }
        if (to.is_const() && !links) {
            if (always) {
                out.add(OpCode::Branch, {}, {ram(to.offset, 1)});
            } else {
                out.add(OpCode::CBranch, {}, {ram(to.offset, 1), f});
            }
            return;
        }
        if (!always) {
            unless(f);
        }
        if (links) {
            out.add(to.is_const() ? OpCode::Call : OpCode::CallInd, {}, {to.is_const() ? ram(to.offset, 1) : to});
        } else {
            out.add(in.op == Op::Bclr ? OpCode::Return : OpCode::BranchInd, {}, {to});
        }
    }
    constexpr void trap_if(Varnode f) {
        if (!f.is_const()) {
            unless(f);
        } else if (f.offset == 0) {
            return;
        }
        tell(UserOp::Trap);
    }

    // ---------------------------------------------------------------------------------- the SPE
    template <Spe kOp>
    constexpr Varnode floating(Varnode a, Varnode b) {
        const auto one = [&](OpCode code, Varnode v) { return out.make(code, 4, {v}); };
        const auto to_unsigned = [&](Varnode v) { return part(out.make(OpCode::FloatTrunc, 8, {v}), 4, 0); };
        if constexpr (kOp == Spe::Add) {
            return word(OpCode::FloatAdd, a, b);
        } else if constexpr (kOp == Spe::Sub) {
            return word(OpCode::FloatSub, a, b);
        } else if constexpr (kOp == Spe::Mul) {
            return word(OpCode::FloatMult, a, b);
        } else if constexpr (kOp == Spe::Div) {
            return word(OpCode::FloatDiv, a, b);
        } else if constexpr (kOp == Spe::Cfsi) {
            return one(OpCode::FloatInt2Float, b);
        } else if constexpr (kOp == Spe::Cfui) {
            return one(OpCode::FloatInt2Float, out.make(OpCode::IntZext, 8, {b}));
        } else if constexpr (kOp == Spe::Ctsiz) {
            return one(OpCode::FloatTrunc, b);
        } else if constexpr (kOp == Spe::Ctsi) {
            return one(OpCode::FloatTrunc, one(OpCode::FloatRound, b));
        } else if constexpr (kOp == Spe::Ctuiz) {
            return to_unsigned(b);
        } else if constexpr (kOp == Spe::Ctui) {
            return to_unsigned(one(OpCode::FloatRound, b));
        } else if constexpr (kOp == Spe::Cfsf) {
            return user(UserOp::FromSignedFraction, 4, {b});
        } else if constexpr (kOp == Spe::Cfuf) {
            return user(UserOp::FromUnsignedFraction, 4, {b});
        } else if constexpr (kOp == Spe::Ctsf) {
            return user(UserOp::ToSignedFraction, 4, {b});
        } else {
            static_assert(kOp == Spe::Ctuf);
            return user(UserOp::ToUnsignedFraction, 4, {b});
        }
    }
    template <Spe kOp>
    constexpr Field relation(Varnode a, Varnode b) {
        constexpr bool kEqual = kOp == Spe::CmpEq || kOp == Spe::TstEq;
        constexpr bool kGreater = kOp == Spe::CmpGt || kOp == Spe::TstGt;
        const Varnode holds = kEqual     ? test(OpCode::FloatEqual, a, b)
                              : kGreater ? test(OpCode::FloatLess, b, a)
                                         : test(OpCode::FloatLess, a, b);
        return {known(false), holds, known(false), known(false)};
    }
    constexpr Varnode sign_cleared(Varnode a) { return out.make(OpCode::FloatAbs, 4, {a}); }
    constexpr Varnode sign_changed(Varnode a) { return out.make(OpCode::FloatNeg, 4, {a}); }
    constexpr Varnode sign_set(Varnode a) { return sign_changed(sign_cleared(a)); }
};

// An instruction's P-code; nothing for one that is not defined.
constexpr std::optional<pcode::Block> lift(uint32_t pc, const Insn& in) {
    pcode::Block block;
    PcodeDomain d{block, pc};
    if (perform(d, in)) {
        return block;
    }
    const auto ea = [&] { return d.add(semantics::base(d, in), d.gpr(in.b)); };
    const auto told = [&](UserOp what) {
        d.tell(what);
        return block;
    };
    switch (in.op) {
        case Op::Sc:
            // A call of what the kernel has for the number: the arguments and the result are where any call has them.
            block.add(pcode::OpCode::CallInd, {}, {d.user(UserOp::SystemCall, 4, {d.gpr(0)})});
            return block;
        case Op::Wait: return told(UserOp::Wait);
        case Op::Mtmsr: d.tell(UserOp::WriteMsr, {d.gpr(in.d)}); return block;
        case Op::Rfi: case Op::Rfci: case Op::Rfdi: case Op::Rfmci:
            block.add(pcode::OpCode::Return, {}, {d.lr()});
            return block;
        case Op::Tlbwe: return told(UserOp::WriteTlb);
        case Op::Tlbre: return told(UserOp::ReadTlb);
        case Op::Tlbsx: d.tell(UserOp::SearchTlb, {ea()}); return block;
        case Op::Tlbivax: d.tell(UserOp::InvalidateTlb, {ea()}); return block;
        case Op::Tlbsync: return block;
        case Op::Illegal: case Op::Count_:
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
        case Op::Stwux: case Op::Lhbrx: case Op::Lwbrx: case Op::Sthbrx: case Op::Stwbrx: case Op::Lmw: case Op::Stmw:
        case Op::Lwarx: case Op::StwcxRc: case Op::Tw: case Op::Twi: case Op::Mfspr: case Op::Mtspr: case Op::Mfmsr:
        case Op::Wrtee: case Op::Wrteei: case Op::Isync: case Op::Msync: case Op::Mbar: case Op::CacheNop:
        case Op::Dcbz: case Op::Efsadd: case Op::Efssub: case Op::Efsmul: case Op::Efsdiv: case Op::Efsabs:
        case Op::Efsnabs: case Op::Efsneg: case Op::Efscmpgt: case Op::Efscmplt: case Op::Efscmpeq: case Op::Efststgt:
        case Op::Efststlt: case Op::Efststeq: case Op::Efscfsi: case Op::Efscfui: case Op::Efscfsf: case Op::Efscfuf:
        case Op::Efsctsi: case Op::Efsctui: case Op::Efsctsiz: case Op::Efsctuiz: case Op::Efsctsf: case Op::Efsctuf:
            break;
    }
    return std::nullopt;
}

}  // namespace sim::e200
