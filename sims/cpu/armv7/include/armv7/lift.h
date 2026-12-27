// The domain in which a value is a P-code varnode (semantics.h): what an instruction is to the decompiler.
//
// The general registers are side by side, little-endian as memory is, so that r0 and r1 together are one for a long
// long. N, Z, C, V, Q and GE's four are registers of their own, one byte each. A condition is a jump over the
// instruction, and on a B the condition of the jump.
//
// A return is what takes LR, or the PC off a stack; another write of the PC is a jump by a table, for Ghidra to find.
// BLX of a register calls through a pointer, and so does an SVC, through one that its number gives, for a kernel's
// clobber what a call does. What is the machine's (the status registers, CP15, the hints, the monitors) are user
// operations, and so is what C has no operator for: saturation, and the reversals.
//
// The VFP and Advanced SIMD are not here yet.
#pragma once

#include <bit>
#include <cstdint>
#include <initializer_list>
#include <optional>

#include "armv7/isa.h"
#include "armv7/semantics.h"
#include "common/pcode.h"

namespace sim::armv7 {

// The register space.
namespace pcode_register {
inline constexpr uint32_t kPc = 0x3C, kN = 0x40, kZ = 0x41, kC = 0x42, kV = 0x43, kQ = 0x44, kGe = 0x48;
inline constexpr uint32_t kEnd = 0x50;
constexpr pcode::Varnode gpr(unsigned n) {
    return {pcode::Space::Register, 4, 4 * n};
}
constexpr pcode::Varnode flag(uint32_t offset) {
    return {pcode::Space::Register, 1, offset};
}
}  // namespace pcode_register

// The user operations, by the numbers language.h gives names to. CP15's registers are numbered CRn, CRm, opc1, opc2, a
// hexadecimal digit each: c7, c10, 4 with an opc1 of 0 is 0x7A04.
enum class UserOp : uint8_t {
    SaturateSigned, SaturateUnsigned, SaturatedSum, SaturatedDifference, ReverseBytes, ReverseBits, MarkExclusive,
    ClaimExclusive, ClearExclusive, ReadCp15, WriteCp15, ReadCpsr, ReadSpsr, WriteCpsr, WriteSpsr, EnableInterrupts,
    DisableInterrupts, ChangeMode, SetBigEndian, SystemCall, SecureMonitorCall, Breakpoint, WaitForInterrupt,
    WaitForEvent, SendEvent, RestoreStatus, SaveReturnState, LoadUserRegisters, StoreUserRegisters, Count_,
};

// What an instruction does not say itself.
struct Around {
    std::optional<uint8_t> it{};        // the condition that an IT block gives it
    std::optional<uint32_t> literal{};  // the word that a load from beside the code finds
};

struct PcodeDomain {
    using Varnode = pcode::Varnode;
    using OpCode = pcode::OpCode;

    pcode::Block& out;
    uint32_t at;    // the instruction's address
    uint32_t next;  // and the next one's
    bool in_it = false;
    std::optional<uint32_t> literal{};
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
            return constant(*literal);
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

    // ---------------------------------------------------------------------------------- control
    constexpr void unless(Varnode f) { out.add(OpCode::CBranch, {}, {ram(next, 1), is(f, false)}); }
    static constexpr bool calls(const Insn& in) {
        return in.op == Op::Bl || in.op == Op::BlxImm || in.op == Op::BlxReg;
    }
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
        // (a pointer to Thumb code is odd, and a table of them in Thumb code has them so)
        const Varnode there = in.has(flag::kThumb) ? both_bits(to, constant(~1u)) : to;
        out.add(calls(in) ? OpCode::CallInd : returns(in) ? OpCode::Return : OpCode::BranchInd, {},
                {calls(in) ? to : there});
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

// An instruction that is about the machine; false for one that is not described.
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
        case Op::Undefined: case Op::Mcrr: case Op::Mrrc: case Op::Count_:
        case Op::VLdr: case Op::VStr: case Op::VLdm: case Op::VStm: case Op::VMovCoreS: case Op::VMovCoreD:
        case Op::VMovCore2S: case Op::VMovCoreScalar: case Op::VMovScalarCore: case Op::VMrs: case Op::VMsr:
        case Op::VMla: case Op::VMls: case Op::VNmla: case Op::VNmls: case Op::VNmul: case Op::VMul: case Op::VAdd:
        case Op::VSub: case Op::VDiv: case Op::VMovImm: case Op::VMovReg: case Op::VAbs: case Op::VNeg:
        case Op::VSqrt: case Op::VCmp: case Op::VCmpe: case Op::VCvtFF: case Op::VCvtToFloat: case Op::VCvtToInt:
        case Op::VCvtFixed: case Op::VCvtHalf: case Op::NeonThreeSame: case Op::NeonThreeDiff: case Op::NeonScalar:
        case Op::NeonShift: case Op::NeonMisc: case Op::NeonImm: case Op::NeonExt: case Op::NeonTbl: case Op::NeonDup:
        case Op::NeonLdStMulti: case Op::NeonLdStLane: case Op::NeonLdStAll:
            break;
    }
    return false;
}

// An instruction's P-code; nothing for one that is not defined, or not described yet.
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
