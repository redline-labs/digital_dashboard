// The domain in which a value is a P-code varnode (semantics.h): what an instruction is to the decompiler.
//
// Memory is flat, and an address is 16 bits. H, X and A are side by side and in that order, for then H:X is a word, big
// endian as memory is, and so is X:A, in which Cosmic's compiler has integers.
//
// The flags are registers of their own. The CCR as a byte is a user operation, read_status() and write_status(), which
// is how a program saves the interrupt mask and puts it back; writing it sets the flags too.
//
// The return address is the register `retaddr`. A call moves SP by its size, for that is where the arguments behind it
// are counted from, and has the caller's SP back when it returns. The register SP here is one more than the CPU's, which
// is at the first free byte: it is at the last one pushed.
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "common/pcode.h"
#include "hc08/isa.h"
#include "hc08/semantics.h"

namespace sim::hc08 {

// The register space.
namespace pcode_register {
inline constexpr uint32_t kH = 0, kX = 1, kA = 2, kSp = 4, kPc = 6, kReturn = 8, kFlags = 0x10;
constexpr pcode::Varnode byte(uint32_t offset) {
    return {pcode::Space::Register, 1, offset};
}
constexpr pcode::Varnode word(uint32_t offset) {
    return {pcode::Space::Register, 2, offset};
}
constexpr pcode::Varnode flag(unsigned n) {  // by its bit in the CCR
    return byte(kFlags + n);
}
}  // namespace pcode_register

// The user operations, by the numbers language.h gives names to.
enum class UserOp : uint8_t {
    EnableInterrupts, DisableInterrupts, InterruptsMasked, IrqPin, ReadStatus, WriteStatus, SoftwareInterrupt, Stop, Wait,
};

struct PcodeDomain {
    using Varnode = pcode::Varnode;
    using OpCode = pcode::OpCode;
    using Result = Sum<Varnode, Varnode>;

    pcode::Block& out;
    uint16_t next;  // the address behind the instruction

    // ---------------------------------------------------------------------------------- registers
    // Copied: what is read stays what it was when the register is written.
    constexpr Varnode copy(Varnode v) { return out.make(OpCode::Copy, v.size, {v}); }
    constexpr void set(Varnode to, Varnode v) { out.add(OpCode::Copy, to, {v}); }
    constexpr Varnode a() { return copy(pcode_register::byte(pcode_register::kA)); }
    constexpr Varnode x() { return copy(pcode_register::byte(pcode_register::kX)); }
    constexpr Varnode h() { return copy(pcode_register::byte(pcode_register::kH)); }
    constexpr Varnode hx() { return copy(pcode_register::word(pcode_register::kH)); }
    constexpr Varnode sp() { return step<2>(kSp, -1); }
    constexpr void set_a(Varnode v) { set(pcode_register::byte(pcode_register::kA), v); }
    constexpr void set_x(Varnode v) { set(pcode_register::byte(pcode_register::kX), v); }
    constexpr void set_h(Varnode v) { set(pcode_register::byte(pcode_register::kH), v); }
    constexpr void set_hx(Varnode v) { set(pcode_register::word(pcode_register::kH), v); }
    constexpr void set_sp(Varnode v) { set(kSp, step<2>(v, 1)); }

    // ---------------------------------------------------------------------------------- arithmetic
    template <unsigned S>
    static constexpr Varnode constant(uint32_t v) {
        return pcode::constant(v, S);
    }
    constexpr Varnode test(OpCode code, Varnode a, Varnode b) { return out.make(code, 1, {a, b}); }
    template <unsigned S>
    constexpr Varnode half(Varnode a, Varnode b, Varnode r) {
        return bit<S>(out.make(OpCode::IntXor, S, {out.make(OpCode::IntXor, S, {a, b}), r}), 4);
    }
    template <unsigned S>
    constexpr Result add(Varnode a, Varnode b) {
        const Varnode carry = test(OpCode::IntCarry, a, b);
        const Varnode overflow = test(OpCode::IntSCarry, a, b);
        const Varnode r = out.make(OpCode::IntAdd, S, {a, b});
        return {r, carry, half<S>(a, b, r), overflow};
    }
    template <unsigned S>
    constexpr Result add(Varnode a, Varnode b, Varnode carry) {
        static_assert(S == 1);
        const Result first = add<S>(a, b);
        const Result second = add<S>(first.value, carry);
        return {second.value, either(first.carry, second.carry), half<S>(a, b, second.value),
                differ(first.overflow, second.overflow)};
    }
    template <unsigned S>
    constexpr Result subtract(Varnode a, Varnode b) {
        const Varnode borrow = test(OpCode::IntLess, a, b);
        const Varnode overflow = test(OpCode::IntSBorrow, a, b);
        const Varnode r = out.make(OpCode::IntSub, S, {a, b});
        return {r, borrow, half<S>(a, b, r), overflow};
    }
    // (a == b and a borrow, rather than a second comparison: the form the decompiler knows a long compare by)
    template <unsigned S>
    constexpr Result subtract(Varnode a, Varnode b, Varnode borrow) {
        static_assert(S == 1);
        const Result first = subtract<S>(a, b);
        const Varnode passed = both(test(OpCode::IntEqual, a, b), borrow);
        const Result second = subtract<S>(first.value, borrow);
        return {second.value, either(first.carry, passed), half<S>(a, b, second.value),
                differ(first.overflow, second.overflow)};
    }
    constexpr Varnode both_bits(Varnode a, Varnode b) { return out.make(OpCode::IntAnd, 1, {a, b}); }
    constexpr Varnode either_bit(Varnode a, Varnode b) { return out.make(OpCode::IntOr, 1, {a, b}); }
    constexpr Varnode one_bit(Varnode a, Varnode b) { return out.make(OpCode::IntXor, 1, {a, b}); }
    constexpr Varnode complement(Varnode a) { return out.make(OpCode::IntNegate, 1, {a}); }
    constexpr Varnode swapped(Varnode a) {
        return either_bit(out.make(OpCode::IntLeft, 1, {a, constant<1>(4)}), out.make(OpCode::IntRight, 1, {a, constant<1>(4)}));
    }
    template <unsigned S>
    constexpr Varnode step(Varnode v, int by) {
        return by == 0 ? v : out.make(OpCode::IntAdd, S, {v, constant<S>(uint32_t(by))});
    }
    template <Op kOp>
    constexpr Varnode shifted(Varnode m) {
        constexpr bool kLeft = kOp == Op::Lsl || kOp == Op::Rol;
        const Varnode v = out.make(kLeft ? OpCode::IntLeft : kOp == Op::Asr ? OpCode::IntSRight : OpCode::IntRight, 1,
                                   {m, constant<1>(1)});
        return kOp == Op::Rol   ? either_bit(v, status(0))
               : kOp == Op::Ror ? either_bit(v, out.make(OpCode::IntLeft, 1, {status(0), constant<1>(7)}))
                                : v;
    }
    constexpr Varnode widened(Varnode v) { return out.make(OpCode::IntZext, 2, {v}); }
    constexpr Varnode multiply(Varnode a, Varnode b) {
        const Varnode wide = widened(a);
        return out.make(OpCode::IntMult, 2, {wide, widened(b)});
    }
    // (where the quotient does not fit, which the manual leaves undefined, not what the interpreter has)
    constexpr Division<Varnode, Varnode> divide(Varnode w, Varnode by) {
        const Varnode wide = widened(by);
        const Varnode quotient = out.make(OpCode::IntDiv, 2, {w, wide});
        const Varnode remainder = low(out.make(OpCode::IntRem, 2, {w, wide}));
        const Varnode q = low(quotient);
        return {q, remainder, zero<1>(q), either(zero<1>(by), test(OpCode::IntLess, constant<2>(0xFF), quotient))};
    }
    constexpr Varnode times(Varnode flag, uint8_t n) { return out.make(OpCode::IntMult, 1, {flag, constant<1>(n)}); }
    constexpr Varnode high(Varnode w) { return out.make(OpCode::SubPiece, 1, {w, pcode::constant(1, 4)}); }
    constexpr Varnode low(Varnode w) { return out.make(OpCode::SubPiece, 1, {w, pcode::constant(0, 4)}); }
    constexpr Varnode joined(Varnode h, Varnode l) { return out.make(OpCode::Piece, 2, {h, l}); }

    // ---------------------------------------------------------------------------------- flags
    static constexpr Varnode known(bool f) { return pcode::constant(f ? 1 : 0, 1); }
    template <unsigned S>
    constexpr Varnode zero(Varnode v) { return test(OpCode::IntEqual, v, constant<S>(0)); }
    template <unsigned S>
    constexpr Varnode sign(Varnode v) { return test(OpCode::IntSLess, v, constant<S>(0)); }
    template <unsigned S>
    constexpr Varnode bit(Varnode v, unsigned n) {
        return invert(zero<S>(out.make(OpCode::IntAnd, S, {v, constant<S>(1u << n)})));
    }
    constexpr Varnode equal(Varnode a, Varnode b) { return test(OpCode::IntEqual, a, b); }
    constexpr Varnode above(Varnode a, uint8_t n) { return test(OpCode::IntLess, constant<1>(n), a); }
    constexpr Varnode invert(Varnode f) { return out.make(OpCode::BoolNegate, 1, {f}); }
    constexpr Varnode both(Varnode f, Varnode g) { return test(OpCode::BoolAnd, f, g); }
    constexpr Varnode either(Varnode f, Varnode g) { return test(OpCode::BoolOr, f, g); }
    constexpr Varnode differ(Varnode f, Varnode g) { return test(OpCode::BoolXor, f, g); }
    constexpr Varnode status(unsigned n) {
        return n == 3 ? user(UserOp::InterruptsMasked, 1) : pcode_register::flag(n);
    }
    constexpr Varnode irq_pin() { return user(UserOp::IrqPin, 1); }
    template <uint8_t kMask>
    constexpr void set_flags(const Status<Varnode>& f) {
        const std::array<std::pair<unsigned, Varnode>, 5> flags{{{0, f.c}, {1, f.z}, {2, f.n}, {4, f.h}, {7, f.v}}};
        for (const auto& [n, flag] : flags) {
            if ((kMask >> n) & 1) {
                set(pcode_register::flag(n), flag);
            }
        }
    }
    constexpr void mask_interrupts(bool on) { tell(on ? UserOp::DisableInterrupts : UserOp::EnableInterrupts); }
    constexpr Varnode ccr() { return user(UserOp::ReadStatus, 1); }
    constexpr void set_ccr(Varnode v) {
        for (const unsigned n : {0u, 1u, 2u, 4u, 7u}) {
            set(pcode_register::flag(n), bit<1>(v, n));
        }
        out.add(OpCode::CallOther, {}, {number_of(UserOp::WriteStatus), v});
    }

    // ---------------------------------------------------------------------------------- memory
    static constexpr Varnode number_of(UserOp what) { return pcode::constant(uint32_t(what), 4); }
    constexpr void tell(UserOp what) { out.add(OpCode::CallOther, {}, {number_of(what)}); }
    constexpr Varnode user(UserOp what, uint8_t size) { return out.make(OpCode::CallOther, size, {number_of(what)}); }

    static constexpr Varnode ram(uint32_t address, uint8_t size) { return {pcode::Space::Ram, size, address}; }
    constexpr Varnode load(Varnode at, uint8_t size = 1) {
        return at.is_const() ? copy(ram(at.offset, size)) : out.make(OpCode::Load, size, {at});
    }
    constexpr void store(Varnode at, Varnode v) {
        if (at.is_const()) {
            set(ram(at.offset, v.size), v);
        } else {
            out.add(OpCode::Store, {}, {at, v});
        }
    }
    constexpr Varnode load_word(Varnode at) { return load(at, 2); }
    constexpr void store_word(Varnode at, Varnode v) { store(at, v); }
    static constexpr Varnode kSp = pcode_register::word(pcode_register::kSp);
    constexpr void push(Varnode v) {
        set(kSp, step<2>(kSp, -1));
        store(kSp, v);
    }
    constexpr Varnode pull() {
        const Varnode v = load(kSp);
        set(kSp, step<2>(kSp, 1));
        return v;
    }

    // ---------------------------------------------------------------------------------- control
    constexpr void branch(const Insn& in, Varnode flag, bool when) {
        const Varnode to = ram(target_of(in, next), 1);
        if (!flag.is_const()) {
            out.add(OpCode::CBranch, {}, {to, when ? flag : invert(flag)});
        } else if ((flag.offset != 0) == when) {
            out.add(OpCode::Branch, {}, {to});
        }
    }
    constexpr void jump(Varnode to) { go(OpCode::Branch, OpCode::BranchInd, to); }
    constexpr void call(Varnode to) {
        set(kSp, step<2>(kSp, -2));
        go(OpCode::Call, OpCode::CallInd, to);
    }
    constexpr void call_to(const Insn& in) { call(constant<2>(target_of(in, next))); }
    constexpr void go(OpCode direct, OpCode indirect, Varnode to) {
        out.add(to.is_const() ? direct : indirect, {}, {to.is_const() ? ram(to.offset, 1) : to});
    }
    constexpr void return_() { out.add(OpCode::Return, {}, {pcode_register::word(pcode_register::kReturn)}); }
};

// An instruction's P-code; nothing for one that is not defined.
constexpr std::optional<pcode::Block> lift(uint16_t pc, const Insn& in) {
    pcode::Block block;
    PcodeDomain d{block, uint16_t(pc + in.length)};
    if (perform(d, in)) {
        return block;
    }
    switch (in.op) {
        case Op::Rti: d.return_(); return block;
        case Op::Swi: d.tell(UserOp::SoftwareInterrupt); return block;
        case Op::Stop: d.tell(UserOp::Stop); return block;
        case Op::Wait: d.tell(UserOp::Wait); return block;
        case Op::Illegal:
        case Op::Brset: case Op::Brclr: case Op::Bset: case Op::Bclr: case Op::Bra: case Op::Brn: case Op::Bhi: case Op::Bls: case Op::Bcc: case Op::Bcs: case Op::Bne: case Op::Beq: case Op::Bhcc: case Op::Bhcs: case Op::Bpl:
        case Op::Bmi: case Op::Bmc: case Op::Bms: case Op::Bil: case Op::Bih: case Op::Bge: case Op::Blt: case Op::Bgt: case Op::Ble: case Op::Bsr: case Op::Neg: case Op::Com: case Op::Lsr: case Op::Ror: case Op::Asr:
        case Op::Lsl: case Op::Rol: case Op::Dec: case Op::Inc: case Op::Tst: case Op::Clr: case Op::Cbeq: case Op::Dbnz: case Op::Mov: case Op::Ldhx: case Op::Sthx: case Op::Cphx: case Op::Aix: case Op::Ais: case Op::Sub: case Op::Cmp: case Op::Sbc: case Op::Cpx: case Op::And: case Op::Bit: case Op::Lda: case Op::Sta:
        case Op::Eor: case Op::Adc: case Op::Ora: case Op::Add: case Op::Jmp: case Op::Jsr: case Op::Ldx: case Op::Stx: case Op::Mul: case Op::Div: case Op::Nsa: case Op::Daa: case Op::Rts: case Op::Tap: case Op::Tpa:
        case Op::Pula: case Op::Psha: case Op::Pulx: case Op::Pshx: case Op::Pulh: case Op::Pshh: case Op::Clrh:
        case Op::Txs: case Op::Tsx: case Op::Tax: case Op::Txa: case Op::Clc: case Op::Sec: case Op::Cli: case Op::Sei: case Op::Rsp: case Op::Nop:
            break;
    }
    return std::nullopt;
}

}  // namespace sim::hc08
