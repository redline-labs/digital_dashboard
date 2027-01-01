// The domain in which a value is a P-code varnode (semantics.h): what an instruction is to the decompiler.
//
// The registers are the file in use; that there is another one is told only where the program changes over. C is a
// register of its own, of one byte.
//
// A return is a jmp r15. A jmp by any other register is one by a table, for Ghidra to find; a jsr calls through a
// pointer, and so does a trap, through one that its number gives, for a system call may do what a call does. What is
// the machine's (the control registers, the enables, the low-power modes) are user operations.
#pragma once

#include <cstdint>
#include <initializer_list>
#include <optional>

#include "common/pcode.h"
#include "mcore/isa.h"
#include "mcore/semantics.h"

namespace sim::mcore {

// The register space.
namespace pcode_register {
inline constexpr uint32_t kPc = 0x40, kC = 0x44;
inline constexpr uint32_t kEnd = 0x48;
constexpr pcode::Varnode gpr(unsigned n) {
    return {pcode::Space::Register, 4, 4 * n};
}
inline constexpr pcode::Varnode kCondition{pcode::Space::Register, 1, kC};
}  // namespace pcode_register

// The user operations, by the numbers language.h gives names to.
enum class UserOp : uint8_t {
    ReadPsr, WritePsr, ReadControl, WriteControl, Enable, Disable, SelectRegisters, HoldInterrupts, ReverseBits, Trap,
    Breakpoint, Stop, Wait, Doze, Count_,
};

struct PcodeDomain {
    using Varnode = pcode::Varnode;
    using OpCode = pcode::OpCode;
    using LongSum = Sum<Varnode, Varnode>;

    pcode::Block& out;
    uint32_t at;
    std::optional<uint32_t> word_there{};  // that a literal is, where the program is known

    static constexpr bool stopped() { return false; }

    // ---------------------------------------------------------------------------------- registers
    // Copied: what is read stays what it was when the register is written.
    constexpr Varnode copy(Varnode v) { return out.make(OpCode::Copy, v.size, {v}); }
    constexpr void set(Varnode to, Varnode v) { out.add(OpCode::Copy, to, {v}); }
    constexpr uint32_t pc() const { return at; }
    constexpr Varnode gpr(unsigned n) { return copy(pcode_register::gpr(n)); }
    constexpr void set_gpr(unsigned n, Varnode v) { set(pcode_register::gpr(n), v); }
    static constexpr Varnode condition() { return pcode_register::kCondition; }
    constexpr void set_condition(Varnode f) { set(pcode_register::kCondition, f); }

    // ---------------------------------------------------------------------------------- arithmetic
    static constexpr Varnode constant(uint32_t v) { return pcode::constant(v, 4); }
    constexpr Varnode word(OpCode code, Varnode a, Varnode b) { return out.make(code, 4, {a, b}); }
    constexpr Varnode test(OpCode code, Varnode a, Varnode b) { return out.make(code, 1, {a, b}); }
    constexpr Varnode number(Varnode f) { return out.make(OpCode::IntZext, 4, {f}); }

    constexpr Varnode add(Varnode a, Varnode b) { return b == constant(0) ? a : word(OpCode::IntAdd, a, b); }
    constexpr Varnode subtract(Varnode a, Varnode b) { return word(OpCode::IntSub, a, b); }
    constexpr LongSum add(Varnode a, Varnode b, Varnode carry) {
        const Varnode first = add(a, b);
        const Varnode more = number(carry);
        const Varnode once = test(OpCode::IntCarry, a, b);
        return {add(first, more), test(OpCode::BoolOr, once, test(OpCode::IntCarry, first, more))};
    }
    constexpr LongSum subtract(Varnode a, Varnode b, Varnode no_borrow) {
        const Varnode first = subtract(a, b);
        const Varnode left = both(equal(a, b), no_borrow);
        const Varnode none = test(OpCode::BoolOr, test(OpCode::IntLess, b, a), left);
        return {subtract(first, number(is(no_borrow, false))), none};
    }
    constexpr Varnode multiply(Varnode a, Varnode b) { return word(OpCode::IntMult, a, b); }
    template <bool kSigned>
    constexpr Varnode divide(Varnode a, Varnode b) { return word(kSigned ? OpCode::IntSDiv : OpCode::IntDiv, a, b); }
    constexpr Varnode both_bits(Varnode a, Varnode b) { return word(OpCode::IntAnd, a, b); }
    constexpr Varnode either_bit(Varnode a, Varnode b) { return word(OpCode::IntOr, a, b); }
    constexpr Varnode one_bit(Varnode a, Varnode b) { return word(OpCode::IntXor, a, b); }
    constexpr Varnode complement(Varnode a) { return out.make(OpCode::IntNegate, 4, {a}); }
    constexpr Varnode part(Varnode v, uint8_t size) { return out.make(OpCode::SubPiece, size, {v, constant(0)}); }
    template <unsigned S>
    constexpr Varnode low(Varnode a) { return number(part(a, S)); }
    template <unsigned S>
    constexpr Varnode extended(Varnode a) { return out.make(OpCode::IntSext, 4, {part(a, S)}); }
    constexpr Varnode leading_zeros(Varnode a) { return out.make(OpCode::LzCount, 4, {a}); }
    constexpr Varnode reversed_bits(Varnode a) { return user(UserOp::ReverseBits, 4, {a}); }
    constexpr Varnode shift_left(Varnode a, Varnode n) { return word(OpCode::IntLeft, a, n); }
    constexpr Varnode shift_right(Varnode a, Varnode n) { return word(OpCode::IntRight, a, n); }
    constexpr Varnode shift_algebraic(Varnode a, Varnode n) { return word(OpCode::IntSRight, a, n); }
    constexpr Varnode rotated(Varnode a, uint32_t n) {
        const Varnode left = shift_left(a, constant(n));
        return either_bit(left, shift_right(a, constant(32 - n)));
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
    constexpr Varnode both(Varnode f, Varnode g) { return test(OpCode::BoolAnd, f, g); }
    constexpr Varnode is(Varnode f, bool what) { return what ? f : out.make(OpCode::BoolNegate, 1, {f}); }
    template <bool kSigned>
    constexpr Varnode less(Varnode a, Varnode b) { return test(kSigned ? OpCode::IntSLess : OpCode::IntLess, a, b); }
    constexpr Varnode equal(Varnode a, Varnode b) {
        return a.is_const() && b.is_const() ? pcode::constant(a == b ? 1 : 0, 1) : test(OpCode::IntEqual, a, b);
    }
    constexpr Varnode zero(Varnode a) { return equal(a, constant(0)); }
    constexpr Varnode bit(Varnode a, unsigned n) {
        return test(OpCode::IntNotEqual, both_bits(a, constant(1u << n)), constant(0));
    }

    // ---------------------------------------------------------------------------------- memory
    static constexpr Varnode ram(uint32_t address, uint8_t size) { return {pcode::Space::Ram, size, address}; }
    template <unsigned S>
    constexpr Varnode load(Varnode ea) {
        const Varnode v = out.make(OpCode::Load, S, {ea});
        return S == 4 ? v : number(v);
    }
    template <unsigned S>
    constexpr void store(Varnode ea, Varnode v) { out.add(OpCode::Store, {}, {ea, S == 4 ? v : part(v, S)}); }
    constexpr Varnode literal(uint32_t address) { return word_there ? constant(*word_there) : copy(ram(address, 4)); }
    struct List {};
    static constexpr List list(bool) { return {}; }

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
        for (const Varnode& v : with) {
            out.add_input(v);
        }
    }
    static constexpr void privileged() {}
    static constexpr void divide_by_zero_if(Varnode) {}
    constexpr Varnode control_register(uint32_t n) {
        return n == control::kPsr ? user(UserOp::ReadPsr, 4) : user(UserOp::ReadControl, 4, {constant(n)});
    }
    constexpr void set_control_register(uint32_t n, Varnode v) {
        if (n == control::kPsr) {
            tell(UserOp::WritePsr, {v});
            set_condition(bit(v, 0));
        } else {
            tell(UserOp::WriteControl, {constant(n), v});
        }
    }
    constexpr void change_flags(bool set_them, uint32_t flags) {
        if (flags == 0) {
            tell(UserOp::SelectRegisters, {constant(set_them ? 1 : 0)});
        } else {
            tell(set_them ? UserOp::Enable : UserOp::Disable, {constant(flags)});
        }
    }
    constexpr void hold_interrupts() { tell(UserOp::HoldInterrupts); }

    // ---------------------------------------------------------------------------------- control
    // (no compiler gives a pointer to code a bit 0: what would take it off is not said)
    static constexpr Varnode code_address(Varnode v) { return v; }
    constexpr void branch(const Insn&, uint32_t to, Varnode f) { out.add(OpCode::CBranch, {}, {ram(to, 1), f}); }
    constexpr void jump(const Insn& in, Varnode to) {
        if (to.is_const()) {
            out.add(OpCode::Branch, {}, {ram(to.offset, 1)});
        } else {
            out.add(in.op == Op::Jmp && in.x == kLinkRegister ? OpCode::Return : OpCode::BranchInd, {}, {to});
        }
    }
    constexpr void call(const Insn&, Varnode to) {
        out.add(to.is_const() ? OpCode::Call : OpCode::CallInd, {}, {to.is_const() ? ram(to.offset, 1) : to});
    }
};

// An instruction's P-code; nothing for one that the core does not have. `literal`: the word that an lrw, jmpi or jsri
// finds, if it cannot change.
constexpr std::optional<pcode::Block> lift(uint32_t pc, const Insn& in, std::optional<uint32_t> literal = {}) {
    pcode::Block block;
    PcodeDomain d{block, pc, literal};
    if (perform(d, in)) {
        return block;
    }
    if (in.op == Op::Trap) {
        // A call of what the system has for the number: the arguments and the result are where any call has them.
        block.add(pcode::OpCode::CallInd, {}, {d.user(UserOp::Trap, 4, {d.constant(in.imm)})});
        return block;
    }
    if (in.op == Op::Rte || in.op == Op::Rfi) {
        block.add(pcode::OpCode::Return, {}, {d.gpr(kLinkRegister)});
        return block;
    }
    if (in.op == Op::Bkpt || in.op == Op::Stop || in.op == Op::Wait || in.op == Op::Doze) {
        d.tell(in.op == Op::Bkpt   ? UserOp::Breakpoint
               : in.op == Op::Stop ? UserOp::Stop
               : in.op == Op::Wait ? UserOp::Wait
                                   : UserOp::Doze);
        return block;
    }
    return std::nullopt;
}

}  // namespace sim::mcore
