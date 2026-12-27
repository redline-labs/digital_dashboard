// The domain in which a value is a P-code varnode (semantics.h): what an instruction is to the decompiler.
//
// The general registers are side by side, little-endian as memory is, so that r0 and r1 together are one for a long
// long. N, Z, C, V, Q and GE's four are registers of their own, one byte each. A condition is a jump over the
// instruction, and on a B the condition of the jump.
//
// A return is what takes LR, or the PC off a stack. BX of another register is a call at the end of a function:
// compilers use no BX for a table. Another write of the PC is a jump by one, for Ghidra to find. BLX of a register
// calls through a pointer, and so does an SVC, through one that its number gives, for a kernel's clobber what a call
// does. What is the machine's (the status registers, CP15, the hints, the monitors) are user operations, and so is what
// C has no operator for: saturation, and the reversals.
//
// The extension registers are side by side too: s0 and s1 are d0, d0 and d1 are q0. A comparison's N, Z, C and V in the
// FPSCR are four registers more, and nothing else of the FPSCR is known here. A conversion rounds as C does, or to the
// nearest. What Advanced SIMD does with the elements of a register is a user operation by the instruction's name, over
// its registers, its immediate and the bits of an element: vmla(q8, q9, q10, 32) has the accumulator first.
#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <initializer_list>
#include <optional>

#include "armv7/isa.h"
#include "armv7/neon.h"
#include "armv7/semantics.h"
#include "common/pcode.h"

namespace sim::armv7 {

// The register space.
namespace pcode_register {
inline constexpr uint32_t kPc = 0x3C, kN = 0x40, kZ = 0x41, kC = 0x42, kV = 0x43, kQ = 0x44, kGe = 0x48;
// N, Z, C and V of the FPSCR, and D0
inline constexpr uint32_t kFloatN = 0x4C, kFloatZ = 0x4D, kFloatC = 0x4E, kFloatV = 0x4F, kExtension = 0x100;
inline constexpr uint32_t kEnd = kExtension + 32 * 8;
constexpr pcode::Varnode gpr(unsigned n) {
    return {pcode::Space::Register, 4, 4 * n};
}
constexpr pcode::Varnode flag(uint32_t offset) {
    return {pcode::Space::Register, 1, offset};
}
// The k-th so many bytes from the start of Dn
constexpr pcode::Varnode extension(unsigned n, uint8_t bytes, unsigned k = 0) {
    return {pcode::Space::Register, bytes, kExtension + 8 * n + bytes * k};
}
}  // namespace pcode_register

// The user operations, by the numbers language.h gives names to. CP15's registers are numbered CRn, CRm, opc1, opc2, a
// hexadecimal digit each: c7, c10, 4 with an opc1 of 0 is 0x7A04.
enum class UserOp : uint8_t {
    SaturateSigned, SaturateUnsigned, SaturatedSum, SaturatedDifference, ReverseBytes, ReverseBits, MarkExclusive,
    ClaimExclusive, ClearExclusive, ReadCp15, WriteCp15, ReadCpsr, ReadSpsr, WriteCpsr, WriteSpsr, EnableInterrupts,
    DisableInterrupts, ChangeMode, SetBigEndian, SystemCall, SecureMonitorCall, Breakpoint, Trap,
    WaitForInterrupt, WaitForEvent, SendEvent, RestoreStatus, SaveReturnState, LoadUserRegisters, StoreUserRegisters,
    // FPSCR; and FPSID, FPEXC and the MVFRs, by VMRS's number
    ReadFpscr, WriteFpscr, ReadExtensionRegister, WriteExtensionRegister,
    ToHalf, FromHalf,
    // k, the bits of an element, and all the words (two in each operand but for the last of three): the k-th register
    // that VLD2 to VLD4 makes of them, or the k-th word that VST2 to VST4 stores
    Deinterleave2, Deinterleave3, Deinterleave4, Interleave2, Interleave3, Interleave4,
    Count_,
};
// Behind them are Advanced SIMD's.
constexpr uint32_t user_operation(NeonOp op, bool is_unsigned) {
    return uint32_t(UserOp::Count_) + neon::kNames.number.at(2 * size_t(op) + (is_unsigned ? 1 : 0));
}

// What an instruction does not say itself.
struct Around {
    std::optional<uint8_t> it{};        // the condition that an IT block gives it
    std::optional<uint64_t> literal{};  // the word, or two, that a load from beside the code finds
};

struct PcodeDomain {
    using Varnode = pcode::Varnode;
    using OpCode = pcode::OpCode;

    pcode::Block& out;
    uint32_t at;    // the instruction's address
    uint32_t next;  // and the next one's
    bool in_it = false;
    std::optional<uint64_t> literal{};
    Varnode guard{};  // the condition of a jump, if it has one

    static constexpr bool stopped() { return false; }

    // ---------------------------------------------------------------------------------- registers
    // Copied: what is read stays what it was when the register is written.
    constexpr Varnode copy(Varnode v) { return out.make(OpCode::Copy, v.size, {v}); }
    constexpr void set(Varnode to, Varnode v) { out.add(OpCode::Copy, to, {v}); }
    constexpr uint32_t pc() const { return at; }
    constexpr Varnode gpr(unsigned n) { return copy(pcode_register::gpr(n)); }
    constexpr void set_gpr(unsigned n, Varnode v) { set(pcode_register::gpr(n), v); }

    // ---------------------------------------------------------------------------------- arithmetic
    static constexpr Varnode constant(uint32_t v) { return pcode::constant(v, 4); }
    constexpr Varnode word(OpCode code, Varnode a, Varnode b) { return out.make(code, 4, {a, b}); }
    constexpr Varnode test(OpCode code, Varnode a, Varnode b) { return out.make(code, 1, {a, b}); }
    constexpr Varnode number(Varnode v) { return out.make(OpCode::IntZext, 4, {v}); }

    constexpr Varnode add(Varnode a, Varnode b) {
        return b.is_const() ? step(a, b.offset) : word(OpCode::IntAdd, a, b);
    }
    constexpr Varnode subtract(Varnode a, Varnode b) {
        return a.is_const() && b.is_const() ? constant(a.offset - b.offset) : word(OpCode::IntSub, a, b);
    }
    constexpr Varnode step(Varnode a, uint32_t by) {
        return a.is_const() ? constant(a.offset + by) : by == 0 ? a : word(OpCode::IntAdd, a, constant(by));
    }
    constexpr Varnode multiply(Varnode a, Varnode b) { return word(OpCode::IntMult, a, b); }
    constexpr Sum<Varnode, Varnode> add(Varnode a, Varnode b, Varnode carry) {
        const Varnode first = word(OpCode::IntAdd, a, b);
        const Varnode more = number(carry);
        const Varnode over = test(OpCode::IntCarry, a, b);
        const Varnode r = word(OpCode::IntAdd, first, more);
        return {r, either(over, test(OpCode::IntCarry, first, more))};
    }
    constexpr Sum<Varnode, Varnode> subtract(Varnode a, Varnode b, Varnode no_borrow) {
        const Varnode first = word(OpCode::IntSub, a, b);
        const Varnode left = both(equal(a, b), no_borrow);
        const Varnode none = either(test(OpCode::IntLess, b, a), left);
        return {word(OpCode::IntSub, first, number(is(no_borrow, false))), none};
    }
    constexpr Varnode carried(Varnode a, Varnode b, Varnode) { return test(OpCode::IntCarry, a, b); }
    constexpr Varnode no_borrow(Varnode a, Varnode b) { return is(test(OpCode::IntLess, a, b), false); }
    constexpr Varnode sum_overflows(Varnode a, Varnode b) { return test(OpCode::IntSCarry, a, b); }
    constexpr Varnode difference_overflows(Varnode a, Varnode b) { return test(OpCode::IntSBorrow, a, b); }
    constexpr Varnode sum_overflows(Varnode a, Varnode b, Varnode r) {
        const Varnode changed = one_bit(a, r);
        return negative(both_bits(changed, one_bit(b, r)));
    }
    constexpr Varnode difference_overflows(Varnode a, Varnode b, Varnode r) {
        const Varnode changed = one_bit(a, r);
        return negative(both_bits(changed, one_bit(a, b)));
    }
    constexpr Varnode both_bits(Varnode a, Varnode b) { return word(OpCode::IntAnd, a, b); }
    constexpr Varnode either_bit(Varnode a, Varnode b) { return word(OpCode::IntOr, a, b); }
    constexpr Varnode one_bit(Varnode a, Varnode b) { return word(OpCode::IntXor, a, b); }
    constexpr Varnode complement(Varnode a) { return out.make(OpCode::IntNegate, 4, {a}); }
    constexpr Varnode part(Varnode v, uint8_t size, uint32_t from) {
        return out.make(OpCode::SubPiece, size, {v, constant(from)});
    }
    template <unsigned S>
    constexpr Varnode extended(Varnode a) { return out.make(OpCode::IntSext, 4, {part(a, S, 0)}); }
    constexpr Varnode shift_left(Varnode a, Varnode n) { return word(OpCode::IntLeft, a, n); }
    constexpr Varnode shift_right(Varnode a, Varnode n) { return word(OpCode::IntRight, a, n); }
    constexpr Varnode shift_algebraic(Varnode a, Varnode n) { return word(OpCode::IntSRight, a, n); }
    constexpr Varnode rotate_right(Varnode a, Varnode amount) {
        const Varnode n = amount.is_const() ? constant(amount.offset & 31) : both_bits(amount, constant(31));
        const Varnode right = shift_right(a, n);
        return either_bit(right, shift_left(a, subtract(constant(32), n)));
    }
    constexpr Varnode leading_zeros(Varnode a) { return out.make(OpCode::LzCount, 4, {a}); }
    constexpr Varnode bytes_reversed(Varnode a) { return user(UserOp::ReverseBytes, 4, {a}); }
    constexpr Varnode bits_reversed(Varnode a) { return user(UserOp::ReverseBits, 4, {a}); }
    template <bool kSigned>
    constexpr Varnode saturated(Varnode a, unsigned bits) {
        return user(kSigned ? UserOp::SaturateSigned : UserOp::SaturateUnsigned, 4, {a, constant(bits)});
    }
    constexpr Varnode saturated_sum(Varnode a, Varnode b) { return user(UserOp::SaturatedSum, 4, {a, b}); }
    constexpr Varnode saturated_difference(Varnode a, Varnode b) {
        return user(UserOp::SaturatedDifference, 4, {a, b});
    }
    // One of two, by a jump inside the instruction.
    constexpr Varnode select(Varnode f, Varnode a, Varnode b) {
        const Varnode r = out.temporary(4);
        set(r, a);
        out.add(OpCode::CBranch, {}, {constant(2), f});
        set(r, b);
        return r;
    }

    // ---------------------------------------------------------------------------------- 64 bits
    constexpr Varnode wide(OpCode code, Varnode a, Varnode b) { return out.make(code, 8, {a, b}); }
    template <bool kSigned>
    constexpr Varnode widened(Varnode a) { return out.make(kSigned ? OpCode::IntSext : OpCode::IntZext, 8, {a}); }
    template <bool kSigned>
    constexpr Varnode product(Varnode a, Varnode b) {
        const Varnode first = widened<kSigned>(a);
        return wide(OpCode::IntMult, first, widened<kSigned>(b));
    }
    constexpr Varnode joined(Varnode high, Varnode low) { return wide(OpCode::Piece, high, low); }
    constexpr Varnode long_sum(Varnode a, Varnode b) { return wide(OpCode::IntAdd, a, b); }
    constexpr Varnode long_difference(Varnode a, Varnode b) { return wide(OpCode::IntSub, a, b); }
    constexpr Varnode low(Varnode l) { return part(l, 4, 0); }
    constexpr Varnode middle(Varnode l) { return part(l, 4, 2); }
    constexpr Varnode high(Varnode l) { return part(l, 4, 4); }
    constexpr Varnode fits(Varnode l) { return test(OpCode::IntEqual, widened<true>(low(l)), l); }

    // ---------------------------------------------------------------------------------- flags
    static constexpr Varnode kMinus = pcode_register::flag(pcode_register::kN);
    static constexpr Varnode kNought = pcode_register::flag(pcode_register::kZ);
    static constexpr Varnode kCarry = pcode_register::flag(pcode_register::kC);
    static constexpr Varnode kOverflow = pcode_register::flag(pcode_register::kV);
    static constexpr Varnode kSaturated = pcode_register::flag(pcode_register::kQ);

    static constexpr Varnode known(bool f) { return pcode::constant(f ? 1 : 0, 1); }
    constexpr Varnode either(Varnode f, Varnode g) { return test(OpCode::BoolOr, f, g); }
    constexpr Varnode both(Varnode f, Varnode g) { return test(OpCode::BoolAnd, f, g); }
    constexpr Varnode same(Varnode f, Varnode g) { return test(OpCode::IntEqual, f, g); }
    constexpr Varnode is(Varnode f, bool what) { return what ? f : out.make(OpCode::BoolNegate, 1, {f}); }
    constexpr Varnode choose(Varnode f, Varnode g, Varnode h) {
        const Varnode first = both(f, g);
        return either(first, both(is(f, false), h));
    }
    template <bool kSigned>
    constexpr Varnode less(Varnode a, Varnode b) { return test(kSigned ? OpCode::IntSLess : OpCode::IntLess, a, b); }
    constexpr Varnode equal(Varnode a, Varnode b) { return test(OpCode::IntEqual, a, b); }
    constexpr Varnode zero(Varnode a) { return equal(a, constant(0)); }
    constexpr Varnode negative(Varnode a) { return less<true>(a, constant(0)); }
    constexpr Varnode bit(Varnode a, unsigned n) {
        return n == 31 ? negative(a) : test(OpCode::IntNotEqual, both_bits(a, constant(1u << n)), constant(0));
    }

    constexpr bool sets_flags(const Insn& in) const {
        return in.has(flag::kS) || (in.has(flag::kSOutsideIt) && !in_it);
    }
    static constexpr Varnode minus() { return kMinus; }
    static constexpr Varnode nought() { return kNought; }
    static constexpr Varnode carry() { return kCarry; }
    static constexpr Varnode overflow() { return kOverflow; }
    constexpr void set_carry(Varnode f) { set(kCarry, f); }
    constexpr void set_overflow(Varnode f) { set(kOverflow, f); }
    constexpr void set_nz(Varnode r) {
        out.add(OpCode::IntSLess, kMinus, {r, constant(0)});
        out.add(OpCode::IntEqual, kNought, {r, constant(0)});
    }
    constexpr void set_nz_long(Varnode l) {
        out.add(OpCode::IntSLess, kMinus, {l, pcode::constant(0, 8)});
        out.add(OpCode::IntEqual, kNought, {l, pcode::constant(0, 8)});
    }
    constexpr void note_saturation(Varnode f) { set(kSaturated, either(kSaturated, f)); }
    static constexpr Varnode greater_or_equal(unsigned k) { return pcode_register::flag(pcode_register::kGe + k); }
    constexpr void set_greater_or_equal(unsigned k, Varnode f) { set(greater_or_equal(k), f); }

    // ---------------------------------------------------------------------------------- memory
    static constexpr Varnode ram(uint32_t address, uint8_t size) { return {pcode::Space::Ram, size, address}; }
    static constexpr void must_align(Varnode, uint32_t, bool) {}
    template <unsigned S>
    static constexpr void aligned(Varnode, bool) {}
    template <unsigned S>
    constexpr Varnode load(Varnode ea, bool) {
        if (S == 4 && literal) {
            return constant(uint32_t(*literal));
        }
        const Varnode v = ea.is_const() ? copy(ram(ea.offset, S)) : out.make(OpCode::Load, S, {ea});
        return S == 4 ? v : number(v);
    }
    template <unsigned S>
    constexpr void store(Varnode ea, Varnode v, bool) {
        const Varnode value = S == 4 ? v : part(v, S, 0);
        if (ea.is_const()) {
            set(ram(ea.offset, S), value);
        } else {
            out.add(OpCode::Store, {}, {ea, value});
        }
    }
    constexpr void mark(Varnode ea, unsigned bytes) { tell(UserOp::MarkExclusive, {ea, constant(bytes)}); }
    constexpr Varnode claim(Varnode ea, unsigned bytes) {
        return user(UserOp::ClaimExclusive, 1, {ea, constant(bytes)});
    }
    constexpr void when(Varnode f, const auto& statements) {
        // (first for their number, then after a jump over so many)
        const pcode::Block before = out;
        statements();
        const auto count = uint32_t(out.ops().size() - before.ops().size());
        out = before;
        out.add(OpCode::CBranch, {}, {constant(count + 1), is(f, false)});
        statements();
    }

    // ---------------------------------------------------------------------------------- the extension registers
    static constexpr void uses_extension(bool) {}
    static constexpr Varnode extension(unsigned n, uint8_t bytes, unsigned k = 0) {
        return pcode_register::extension(n, bytes, k);
    }
    constexpr Varnode doubleword(unsigned n) { return copy(extension(n, 8)); }
    constexpr void set_doubleword(unsigned n, Varnode l) { set(extension(n, 8), l); }
    constexpr Varnode element(unsigned n, uint8_t bytes, unsigned k) {
        return bytes == 4 ? copy(extension(n, 4, k)) : number(extension(n, bytes, k));
    }
    constexpr void set_element(unsigned n, uint8_t bytes, unsigned k, Varnode v) {
        set(extension(n, bytes, k), bytes == 4 ? v : part(v, bytes, 0));
    }
    constexpr Varnode long_both(Varnode a, Varnode b) { return wide(OpCode::IntAnd, a, b); }
    constexpr Varnode long_either(Varnode a, Varnode b) { return wide(OpCode::IntOr, a, b); }
    constexpr Varnode long_one(Varnode a, Varnode b) { return wide(OpCode::IntXor, a, b); }
    constexpr Varnode long_complement(Varnode a) { return out.make(OpCode::IntNegate, 8, {a}); }
    constexpr Varnode twice(Varnode v) { return out.make(OpCode::Piece, uint8_t(2 * v.size), {v, v}); }
    constexpr Varnode repeated(Varnode v, uint8_t bytes) {
        Varnode all = bytes == 4 ? v : part(v, bytes, 0);
        while (all.size < 8) {
            all = twice(all);
        }
        return all;
    }
    constexpr Varnode load_elements(Varnode ea, unsigned) {
        if (literal) {
            return joined(constant(uint32_t(*literal >> 32)), constant(uint32_t(*literal)));
        }
        return load_whole(ea, 8);
    }
    constexpr void store_elements(Varnode ea, unsigned, Varnode l) { store_whole(ea, l); }
    constexpr Varnode load_quadword(Varnode ea) { return load_whole(ea, 16); }
    constexpr void store_quadword(Varnode ea, unsigned n) { store_whole(ea, copy(extension(n, 16))); }
    constexpr void set_quadword(unsigned n, Varnode q) { set(extension(n, 16), q); }
    constexpr Varnode load_whole(Varnode ea, uint8_t bytes) {
        return ea.is_const() ? copy(ram(ea.offset, bytes)) : out.make(OpCode::Load, bytes, {ea});
    }
    constexpr void store_whole(Varnode ea, Varnode v) {
        if (ea.is_const()) {
            set(ram(ea.offset, v.size), v);
        } else {
            out.add(OpCode::Store, {}, {ea, v});
        }
    }

    // ---------------------------------------------------------------------------------- floating point
    static constexpr Varnode kFloatMinus = pcode_register::flag(pcode_register::kFloatN);
    static constexpr Varnode kFloatNought = pcode_register::flag(pcode_register::kFloatZ);
    static constexpr Varnode kFloatCarry = pcode_register::flag(pcode_register::kFloatC);
    static constexpr Varnode kFloatOverflow = pcode_register::flag(pcode_register::kFloatV);

    constexpr Varnode of_float(OpCode code, Varnode a) { return out.make(code, a.size, {a}); }
    constexpr Varnode of_floats(OpCode code, Varnode a, Varnode b) { return out.make(code, a.size, {a, b}); }
    constexpr Varnode float_sum(Varnode a, Varnode b) { return of_floats(OpCode::FloatAdd, a, b); }
    constexpr Varnode float_difference(Varnode a, Varnode b) { return of_floats(OpCode::FloatSub, a, b); }
    constexpr Varnode float_product(Varnode a, Varnode b) { return of_floats(OpCode::FloatMult, a, b); }
    constexpr Varnode float_quotient(Varnode a, Varnode b) { return of_floats(OpCode::FloatDiv, a, b); }
    constexpr Varnode float_negative(Varnode a) { return of_float(OpCode::FloatNeg, a); }
    constexpr Varnode float_magnitude(Varnode a) { return of_float(OpCode::FloatAbs, a); }
    constexpr Varnode float_root(Varnode a) { return of_float(OpCode::FloatSqrt, a); }
    constexpr void compare(Varnode a, Varnode b, bool) {
        const Varnode below = test(OpCode::FloatLess, a, b);
        set(kFloatMinus, below);
        set(kFloatNought, test(OpCode::FloatEqual, a, b));
        set(kFloatCarry, is(below, false));  // (which one that is none is, too)
        const Varnode first = out.make(OpCode::FloatNaN, 1, {a});
        set(kFloatOverflow, either(first, out.make(OpCode::FloatNaN, 1, {b})));
    }
    constexpr void take_comparison() {
        set(kMinus, kFloatMinus);
        set(kNought, kFloatNought);
        set(kCarry, kFloatCarry);
        set(kOverflow, kFloatOverflow);
    }
    constexpr Varnode to_double(Varnode a) { return out.make(OpCode::FloatFloat2Float, 8, {a}); }
    constexpr Varnode to_single(Varnode a) { return out.make(OpCode::FloatFloat2Float, 4, {a}); }
    constexpr Varnode to_half(Varnode a) { return user(UserOp::ToHalf, 4, {a}); }
    constexpr Varnode from_half(Varnode a) { return user(UserOp::FromHalf, 4, {a}); }
    // Two to a power from -32 to 32
    constexpr Varnode power(int exponent, uint8_t size) {
        return size == 4 ? constant(uint32_t(127 + exponent) << 23)
                         : joined(constant(uint32_t(1023 + exponent) << 20), constant(0));
    }
    constexpr Varnode to_integer(Varnode a, Fixed as, bool truncates) {
        Varnode v = as.fraction == 0 ? a : float_product(a, power(int(as.fraction), a.size));
        if (!truncates) {
            v = of_float(OpCode::FloatRound, v);
        }
        return as.is_unsigned ? low(out.make(OpCode::FloatTrunc, 8, {v})) : out.make(OpCode::FloatTrunc, 4, {v});
    }
    template <bool kDouble>
    constexpr Varnode from_integer(Varnode v, Fixed as) {
        constexpr uint8_t kSize = kDouble ? 8 : 4;
        const Varnode whole = as.bits == 32 ? v : part(v, 2, 0);
        const Varnode number = as.is_unsigned ? out.make(OpCode::IntZext, 8, {whole}) : whole;
        const Varnode r = out.make(OpCode::FloatInt2Float, kSize, {number});
        return as.fraction == 0 ? r : float_product(r, power(-int(as.fraction), kSize));
    }
    constexpr Varnode extension_register(uint32_t n) {
        return n == 1 ? user(UserOp::ReadFpscr, 4) : user(UserOp::ReadExtensionRegister, 4, {constant(n)});
    }
    constexpr void set_extension_register(uint32_t n, Varnode v) {
        if (n != 1) {
            tell(UserOp::WriteExtensionRegister, {constant(n), v});
            return;
        }
        set(kFloatMinus, bit(v, 31));
        set(kFloatNought, bit(v, 30));
        set(kFloatCarry, bit(v, 29));
        set(kFloatOverflow, bit(v, 28));
        tell(UserOp::WriteFpscr, {v});
    }

    // ---------------------------------------------------------------------------------- the machine
    static constexpr Varnode number_of(UserOp what) { return constant(uint32_t(what)); }
    constexpr void tell(UserOp what, std::initializer_list<Varnode> with = {}) { other(what, {}, with); }
    constexpr Varnode user(UserOp what, uint8_t size, std::initializer_list<Varnode> with = {}) {
        const Varnode r = out.temporary(size);
        other(what, r, with);
        return r;
    }
    constexpr void other(UserOp what, Varnode r, std::initializer_list<Varnode> with) {
        out.add(OpCode::CallOther, r, {number_of(what)});
        for (const Varnode v : with) {
            out.add_input(v);
        }
    }

    // ---------------------------------------------------------------------------------- control
    constexpr void unless(Varnode f) { out.add(OpCode::CBranch, {}, {ram(next, 1), is(f, false)}); }
    static constexpr bool calls(const Insn& in) {
        return in.op == Op::Bl || in.op == Op::BlxImm || in.op == Op::BlxReg;
    }
    // Whether it calls through a pointer, and returns
    static constexpr bool ends_with_a_call(const Insn& in) { return in.op == Op::Bx && in.rm < 14; }
    // Whether it takes LR, or loads the PC from a stack: r11 is where a frame's registers may be, too.
    static constexpr bool returns(const Insn& in) {
        return (in.op == Op::Bx && in.rm == 14) || (in.op == Op::Mov && !in.has(flag::kImm) && in.rm == 14) ||
               in.op == Op::Ldm ||
               (in.op == Op::Ldr && in.rn == 13 && in.has(flag::kW));
    }
    constexpr void jump(const Insn& in, Varnode to) {
        if (to.is_const()) {
            const Varnode there = ram(to.offset & ~1u, 1);
            if (calls(in)) {
                out.add(OpCode::Call, {}, {there});
            } else if (guard.size != 0) {
                out.add(OpCode::CBranch, {}, {there, guard});
            } else {
                out.add(OpCode::Branch, {}, {there});
            }
            return;
        }
        if (ends_with_a_call(in)) {
            out.add(OpCode::CallInd, {}, {to});
            out.add(OpCode::Return, {}, {pcode_register::gpr(14)});
            return;
        }
        // (odd for Thumb code, as it is in a table: whoever follows it takes that off)
        out.add(calls(in) ? OpCode::CallInd : returns(in) ? OpCode::Return : OpCode::BranchInd, {}, {to});
    }
    constexpr void jump_if(Varnode f, uint32_t to) { out.add(OpCode::CBranch, {}, {ram(to, 1), f}); }
    constexpr void exchange(const Insn& in, Varnode to) { jump(in, to); }
    constexpr void return_from_exception(const Insn&, Varnode to) {
        tell(UserOp::RestoreStatus);
        out.add(OpCode::Return, {}, {to.is_const() ? copy(to) : to});
    }
};

// What of MRS, MSR and the like is the flags' stays with them: here they are registers.
constexpr void write_status(PcodeDomain& d, const Insn& in) {
    const auto v = in.has(flag::kImm) ? d.constant(in.imm) : d.gpr(in.rn);
    if (in.has(flag::kSpsr)) {
        d.tell(UserOp::WriteSpsr, {v, d.constant(in.imm2)});
        return;
    }
    if ((in.imm2 & 8) != 0) {
        d.set(d.kMinus, d.bit(v, 31));
        d.set(d.kNought, d.bit(v, 30));
        d.set(d.kCarry, d.bit(v, 29));
        d.set(d.kOverflow, d.bit(v, 28));
        d.set(d.kSaturated, d.bit(v, 27));
    }
    if ((in.imm2 & 4) != 0) {
        for (unsigned k = 0; k < 4; ++k) {
            d.set_greater_or_equal(k, d.bit(v, 16 + k));
        }
    }
    if ((in.imm2 & 3) != 0) {
        d.tell(UserOp::WriteCpsr, {v, d.constant(in.imm2)});
    }
}

// VLD2 to VLD4 and VST2 to VST4 of whole registers: 64 bits at a time, and what goes where is a user operation's.
constexpr void lift_structures(PcodeDomain& d, const Insn& in) {
    using Varnode = pcode::Varnode;
    const bool loads = NeonOp(in.sub) == NeonOp::Vld;
    const uint32_t members = in.imm & 0xF;
    const uint32_t groups = in.imm >> 4 & 0xF;
    const uint32_t apart = in.imm >> 8 & 0xF;
    const auto what = UserOp(uint32_t(loads ? UserOp::Deinterleave2 : UserOp::Interleave2) + members - 2);
    const auto base = d.gpr(in.rn);
    std::array<Varnode, 8> results{};
    for (uint32_t group = 0; group < groups; ++group) {
        const auto place = [&](uint32_t k) { return (in.rd + group + k * apart) & 31; };
        const auto address = [&](uint32_t k) { return d.step(base, 8 * (group * members + k)); };
        std::array<Varnode, 4> from{};
        for (uint32_t k = 0; k < members; ++k) {
            from.at(k) = loads ? d.load_elements(address(k), in.size) : d.doubleword(place(k));
        }
        const Varnode first = d.out.make(pcode::OpCode::Piece, 16, {from[1], from[0]});
        const Varnode rest = members == 4 ? d.out.make(pcode::OpCode::Piece, 16, {from[3], from[2]}) : from[2];
        for (uint32_t k = 0; k < members; ++k) {
            const Varnode r = d.user(what, 8, {d.constant(k), d.constant(8u * in.size), first});
            if (members > 2) {
                d.out.add_input(rest);
            }
            results.at(group * members + k) = r;
        }
        for (uint32_t k = 0; !loads && k < members; ++k) {
            d.store_elements(address(k), in.size, results.at(group * members + k));
        }
    }
    for (uint32_t k = 0; loads && k < groups * members; ++k) {
        d.set_doubleword((in.rd + k / members + k % members * apart) & 31, results.at(k));
    }
    if (in.rm != 15) {
        d.set_gpr(in.rn, in.rm == 13 ? d.step(base, 8 * groups * members) : d.add(base, d.gpr(in.rm)));
    }
}

// What Advanced SIMD does with the elements of its registers, by its name
constexpr bool lift_elements(PcodeDomain& d, const Insn& in) {
    using neon::Form;
    const auto op = NeonOp(in.sub);
    const neon::Operation what = neon::operation(op);
    const neon::Lengths bytes = neon::lengths(in);
    const auto rd = d.extension(in.rd, bytes.d);
    const auto rn = d.extension(in.rn, bytes.n);
    const auto rm = d.extension(in.rm, bytes.m);
    const auto start = [&](pcode::Varnode to) {
        d.out.add(pcode::OpCode::CallOther, to, {d.constant(user_operation(op, in.has(flag::kUnsigned)))});
        if (what.keeps) {
            d.out.add_input(rd);
        }
    };
    const auto finish = [&](std::initializer_list<pcode::Varnode> with) {
        for (const pcode::Varnode v : with) {
            d.out.add_input(v);
        }
        return true;
    };
    const auto bits = d.constant(8u * in.size);
    const auto number = d.constant(neon::number(in));
    switch (what.form) {
        case Form::Same: case Form::Long: case Form::Wide: case Form::Narrow: start(rd); return finish({rn, rm, bits});
        case Form::Reversed: start(rd); return finish({rm, rn, bits});
        case Form::Scalar: case Form::LongScalar:
            start(rd);
            return finish({rn, d.extension(in.rm, in.size, in.imm), bits});
        case Form::Shift: case Form::LongShift: case Form::NarrowShift: start(rd); return finish({rm, number, bits});
        case Form::Unary: case Form::LongUnary: case Form::NarrowUnary: start(rd); return finish({rm, bits});
        case Form::WithZero: start(rd); return finish({rm, d.constant(0), bits});
        case Form::Exchange: {
            const auto first = d.out.temporary(bytes.d);
            const auto second = d.out.temporary(bytes.d);
            start(first);
            finish({rm, bits, d.constant(0)});
            start(second);
            finish({rm, bits, d.constant(1)});
            d.set(rd, first);
            d.set(rm, second);
            return true;
        }
        case Form::Extract: start(rd); return finish({rn, rm, number});
        case Form::Table: {
            start(rd);
            d.out.add_input(d.extension(in.rn, bytes.n > 8 ? 16 : 8));
            if (bytes.n > 16) {
                d.out.add_input(d.extension(in.rn + 2u, uint8_t(bytes.n - 16)));
            }
            return finish({rm});
        }
        case Form::Immediate: case Form::Repeat: case Form::Structure: break;
    }
    return false;
}

// An instruction that no engine shares with another; false for one that is not described.
constexpr bool lift_system(PcodeDomain& d, const Insn& in) {
    // (of Insn::imm: opc1, CRn, CRm and opc2 from the lowest digit)
    const uint32_t n = in.imm;
    const uint32_t cp15 = (n << 8 & 0xF000) | (n & 0xF00) | (n << 4 & 0xF0) | (n >> 12 & 0xF);
    const uint32_t coprocessor = n >> 16 & 0xF;
    switch (in.op) {
        case Op::Ldm: case Op::Stm: {
            if (in.has(flag::kReturn)) {
                Insn plain = in;
                plain.flags &= ~(flag::kReturn | flag::kUser);
                d.tell(UserOp::RestoreStatus);
                return perform(d, plain);
            }
            const uint32_t bytes = 4 * uint32_t(std::popcount(in.reglist));
            const auto first = d.step(d.gpr(in.rn), in.has(flag::kU) ? (in.has(flag::kP) ? 4u : 0u)
                                                                     : (in.has(flag::kP) ? 0u : 4u) - bytes);
            d.tell(in.op == Op::Ldm ? UserOp::LoadUserRegisters : UserOp::StoreUserRegisters,
                   {first, d.constant(in.reglist)});
            return true;  // (this one may not write its base)
        }
        case Op::Clrex: d.tell(UserOp::ClearExclusive); return true;
        case Op::Mrs:
            d.set_gpr(in.rd, d.user(in.has(flag::kSpsr) ? UserOp::ReadSpsr : UserOp::ReadCpsr, 4));
            return true;
        case Op::Msr: write_status(d, in); return true;
        case Op::Cps:
            if ((in.imm & 7) != 0) {
                const bool enables = in.has(flag::kCpsIe);
                d.tell(enables ? UserOp::EnableInterrupts : UserOp::DisableInterrupts, {d.constant(in.imm)});
            }
            if (in.has(flag::kCpsMode)) {
                d.tell(UserOp::ChangeMode, {d.constant(in.imm2)});
            }
            return true;
        case Op::Srs: d.tell(UserOp::SaveReturnState, {d.constant(in.imm2)}); return true;
        case Op::Rfe: {
            const auto base = d.gpr(in.rn);
            const auto first = d.step(base, in.has(flag::kU) ? (in.has(flag::kP) ? 4u : 0u)
                                                             : (in.has(flag::kP) ? 0u - 8u : 0u - 4u));
            const auto to = d.template load<4>(first, false);
            if (in.has(flag::kW)) {
                d.set_gpr(in.rn, d.step(base, in.has(flag::kU) ? 8u : 0u - 8u));
            }
            d.return_from_exception(in, to);
            return true;
        }
        case Op::Setend: d.tell(UserOp::SetBigEndian, {d.constant(in.imm)}); return true;
        case Op::Svc: case Op::Smc:
            // A call of what the kernel has for the number: arguments and result are where any call has them.
            d.out.add(pcode::OpCode::CallInd, {},
                      {d.user(in.op == Op::Svc ? UserOp::SystemCall : UserOp::SecureMonitorCall, 4, {d.constant(n)})});
            return true;
        case Op::Bkpt: d.tell(UserOp::Breakpoint, {d.constant(n)}); return true;
        case Op::Yield: return true;
        case Op::Wfe: d.tell(UserOp::WaitForEvent); return true;
        case Op::Wfi: d.tell(UserOp::WaitForInterrupt); return true;
        case Op::Sev: d.tell(UserOp::SendEvent); return true;
        case Op::Mcr:
            if (coprocessor == 15) {
                d.tell(UserOp::WriteCp15, {d.constant(cp15), semantics::reg(d, in, in.rd)});
            }
            return coprocessor == 14 || coprocessor == 15;  // (14: the debug registers, with nothing behind them)
        case Op::Mrc: {
            if (coprocessor != 14 && coprocessor != 15) {
                return false;
            }
            const auto v = coprocessor == 14 ? d.constant(0) : d.user(UserOp::ReadCp15, 4, {d.constant(cp15)});
            if (in.rd == 15) {
                d.set(d.kMinus, d.bit(v, 31));
                d.set(d.kNought, d.bit(v, 30));
                d.set(d.kCarry, d.bit(v, 29));
                d.set(d.kOverflow, d.bit(v, 28));
            } else {
                d.set_gpr(in.rd, v);
            }
            return true;
        }
        case Op::It: return true;
        case Op::NeonThreeSame: case Op::NeonThreeDiff: case Op::NeonScalar: case Op::NeonShift: case Op::NeonMisc:
        case Op::NeonExt: case Op::NeonTbl:
            return lift_elements(d, in);
        case Op::NeonLdStMulti: lift_structures(d, in); return true;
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
        case Op::Tbb: case Op::Tbh: case Op::Ldr: case Op::Ldrb: case Op::Ldrh: case Op::Ldrsb: case Op::Ldrsh:
        case Op::Ldrd:
        case Op::Str: case Op::Strb: case Op::Strh: case Op::Strd: case Op::Ldrex: case Op::Ldrexb: case Op::Ldrexh:
        case Op::Ldrexd: case Op::Strex: case Op::Strexb: case Op::Strexh: case Op::Strexd: case Op::Swp: case Op::Swpb:
        case Op::Pld: case Op::Pli: case Op::Nop: case Op::Dmb: case Op::Dsb: case Op::Isb:
        case Op::Undefined:
            if (!is_udf(in)) {
                return false;
            }
            // It never gets any further. (the same instruction again: Ghidra has no operation that stops)
            d.tell(UserOp::Trap, {d.constant(udf_number(in))});
            d.out.add(pcode::OpCode::Branch, {}, {d.ram(d.at, 1)});
            return true;
        case Op::Mcrr: case Op::Mrrc: case Op::Count_:
        case Op::VLdr: case Op::VStr: case Op::VLdm: case Op::VStm: case Op::VMovCoreS: case Op::VMovCoreD:
        case Op::VMovCore2S: case Op::VMovCoreScalar: case Op::VMovScalarCore: case Op::VMrs: case Op::VMsr:
        case Op::VMla: case Op::VMls: case Op::VNmla: case Op::VNmls: case Op::VNmul: case Op::VMul: case Op::VAdd:
        case Op::VSub: case Op::VDiv: case Op::VMovImm: case Op::VMovReg: case Op::VAbs: case Op::VNeg:
        case Op::VSqrt: case Op::VCmp: case Op::VCmpe: case Op::VCvtFF: case Op::VCvtToFloat: case Op::VCvtToInt:
        case Op::VCvtFixed: case Op::VCvtHalf: case Op::NeonImm: case Op::NeonDup: case Op::NeonLdStLane:
        case Op::NeonLdStAll:
            break;
    }
    return false;
}

// An instruction's P-code; nothing for one that is not defined, or not described.
constexpr std::optional<pcode::Block> lift(uint32_t pc, const Insn& in, const Around& around = {}) {
    pcode::Block block;
    PcodeDomain d{block, pc, pc + in.length, around.it.has_value(), around.literal};
    const uint32_t cond = around.it.value_or(in.cond);
    if (!is_always(cond)) {
        const auto f = semantics::condition(d, cond);
        if (in.op == Op::B) {
            d.guard = f;
        } else {
            d.unless(f);
        }
    }
    if (!perform(d, in) && !lift_system(d, in)) {
        return std::nullopt;
    }
    return block;
}

}  // namespace sim::armv7
