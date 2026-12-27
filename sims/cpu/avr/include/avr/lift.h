// The domain in which a value is a P-code varnode (semantics.h): what an instruction is to the decompiler.
//
// Addresses are the debugger's (target.h): flash in bytes from 0, the data space at 800000h. A pointer into the data
// space is 16 bits, and the segment operation puts it there: segment(page, offset) = page << 16 | offset, with 80h for
// a page. That page is a register the AVR does not have, because the decompiler wants a near pointer's page in one.
//
// The flags are registers of their own. SREG as a byte is a user operation, read_status() and write_status(), which is
// how a program saves the interrupt flag and puts it back; writing it sets the flags too.
//
// The return address is the register `retaddr`. A call moves SP by its size, for that is where the arguments behind it
// are counted from, and has the caller's SP back when it returns. A call to the next instruction is how compilers make
// two bytes of room on the stack in one word, and is that here.
#pragma once

#include <cstdint>
#include <optional>

#include "avr/core.h"
#include "avr/isa.h"
#include "avr/memory_map.h"
#include "avr/semantics.h"
#include "common/pcode.h"

namespace sim::avr {

// The register space: r0 to r31 from 0, so that a pair is a word.
namespace pcode_register {
inline constexpr uint32_t kSp = 0x20, kPc = 0x24, kDataPage = 0x26, kReturn = 0x28, kFlags = 0x30;  // C Z N V S H T
constexpr pcode::Varnode byte(uint32_t offset) {
    return {pcode::Space::Register, 1, offset};
}
constexpr pcode::Varnode word(uint32_t offset) {
    return {pcode::Space::Register, 2, offset};
}
constexpr pcode::Varnode flag(unsigned n) {  // by its bit in SREG
    return byte(kFlags + n);
}
}  // namespace pcode_register

// The user operations, by the numbers language.h gives names to.
enum class UserOp : uint8_t {
    Segment, EnableInterrupts, DisableInterrupts, InterruptsEnabled, ReadStatus, WriteStatus, Sleep, Break,
    ResetWatchdog, StoreFlash,
};
inline constexpr uint32_t kSegmentOp = uint32_t(UserOp::Segment);
inline constexpr uint16_t kDataPage = kDataBase >> 16;
constexpr uint32_t segment(uint32_t page, uint32_t offset) {
    return (page << 16) | offset;
}

struct PcodeDomain {
    using Varnode = pcode::Varnode;
    using OpCode = pcode::OpCode;
    using Result = Sum<Varnode, Varnode>;

    pcode::Block& out;
    uint32_t next;     // the word address behind the instruction
    uint32_t skip_to;  // and behind the one after it

    // ---------------------------------------------------------------------------------- registers
    // Copied: what is read stays what it was when the register is written.
    constexpr Varnode reg(unsigned r) { return copy(pcode_register::byte(r)); }
    constexpr void set_reg(unsigned r, Varnode v) { set(pcode_register::byte(r), v); }
    constexpr Varnode pair(unsigned r) { return copy(pcode_register::word(r)); }
    constexpr void set_pair(unsigned r, Varnode v) { set(pcode_register::word(r), v); }
    constexpr void copy_pair(unsigned to, unsigned from) { set_pair(to, pcode_register::word(from)); }
    constexpr Varnode copy(Varnode v) { return out.make(OpCode::Copy, v.size, {v}); }
    constexpr void set(Varnode to, Varnode v) { out.add(OpCode::Copy, to, {v}); }

    // ---------------------------------------------------------------------------------- arithmetic
    template <unsigned S>
    static constexpr Varnode constant(uint32_t v) {
        return pcode::constant(v, S);
    }
    constexpr Varnode test(OpCode code, Varnode a, Varnode b) { return out.make(code, 1, {a, b}); }
    template <unsigned S>
    constexpr Varnode half(Varnode a, Varnode b, Varnode r) {
        return bit<S>(out.make(OpCode::IntXor, S, {out.make(OpCode::IntXor, S, {a, b}), r}), 8 * S - 4);
    }
    template <unsigned S>
    constexpr Result add(Varnode a, Varnode b) {
        const Varnode carry = test(OpCode::IntCarry, a, b);
        const Varnode overflow = test(OpCode::IntSCarry, a, b);
        const Varnode r = out.make(OpCode::IntAdd, S, {a, b});
        return {r, carry, half<S>(a, b, r), overflow, differ(sign<S>(r), overflow)};
    }
    template <unsigned S>
    constexpr Result add(Varnode a, Varnode b, Varnode carry) {
        const Result first = add<S>(a, b);
        const Result second = add<S>(first.value, number<S>(carry));
        const Varnode overflow = differ(first.overflow, second.overflow);
        return {second.value, either(first.carry, second.carry), half<S>(a, b, second.value), overflow,
                differ(sign<S>(second.value), overflow)};
    }
    template <unsigned S>
    constexpr Result subtract(Varnode a, Varnode b) {
        const Varnode borrow = test(OpCode::IntLess, a, b);
        const Varnode overflow = test(OpCode::IntSBorrow, a, b);
        const Varnode less = test(OpCode::IntSLess, a, b);
        const Varnode r = out.make(OpCode::IntSub, S, {a, b});
        return {r, borrow, half<S>(a, b, r), overflow, less};
    }
    // (a == b and a borrow, rather than a second comparison: the form the decompiler knows a long compare by)
    template <unsigned S>
    constexpr Result subtract(Varnode a, Varnode b, Varnode borrow) {
        const Result first = subtract<S>(a, b);
        const Varnode passed = both(test(OpCode::IntEqual, a, b), borrow);
        const Result second = subtract<S>(first.value, number<S>(borrow));
        return {second.value, either(first.carry, passed), half<S>(a, b, second.value),
                differ(first.overflow, second.overflow), either(first.less, passed)};
    }
    template <unsigned S>
    constexpr Varnode number(Varnode flag) {
        return S == 1 ? flag : out.make(OpCode::IntZext, S, {flag});
    }
    constexpr Result compare(Varnode a, Varnode b) { return subtract<1>(a, b); }
    constexpr Result compare(Varnode a, Varnode b, Varnode borrow) { return subtract<1>(a, b, borrow); }
    constexpr Varnode both_bits(Varnode a, Varnode b) { return out.make(OpCode::IntAnd, 1, {a, b}); }
    constexpr Varnode either_bit(Varnode a, Varnode b) { return out.make(OpCode::IntOr, 1, {a, b}); }
    constexpr Varnode one_bit(Varnode a, Varnode b) { return out.make(OpCode::IntXor, 1, {a, b}); }
    constexpr Varnode complement(Varnode a) { return out.make(OpCode::IntNegate, 1, {a}); }
    constexpr Varnode swapped(Varnode a) {
        return either_bit(out.make(OpCode::IntLeft, 1, {a, constant<1>(4)}), out.make(OpCode::IntRight, 1, {a, constant<1>(4)}));
    }
    constexpr Varnode step(Varnode w, int by) {
        return by == 0 ? w : out.make(OpCode::IntAdd, 2, {w, constant<2>(uint32_t(by))});
    }
    template <Op kOp>
    constexpr Varnode shifted(Varnode a) {
        const Varnode v = out.make(kOp == Op::Asr ? OpCode::IntSRight : OpCode::IntRight, 1, {a, constant<1>(1)});
        return kOp == Op::Ror ? either_bit(v, out.make(OpCode::IntLeft, 1, {c(), constant<1>(7)})) : v;
    }
    constexpr Varnode multiply(bool a_signed, bool b_signed, Varnode a, Varnode b) {
        const auto wide = [this](bool is_signed, Varnode v) {
            return out.make(is_signed ? OpCode::IntSext : OpCode::IntZext, 2, {v});
        };
        const Varnode wide_a = wide(a_signed, a);
        return out.make(OpCode::IntMult, 2, {wide_a, wide(b_signed, b)});
    }
    constexpr Varnode doubled(Varnode w) { return out.make(OpCode::IntLeft, 2, {w, constant<2>(1)}); }
    constexpr Varnode with_t(Varnode a, unsigned n) {
        return either_bit(both_bits(a, constant<1>(~(1u << n))), out.make(OpCode::IntLeft, 1, {status(6), constant<1>(n)}));
    }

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
    constexpr Varnode still_zero(Varnode v) { return both(zero<1>(v), status(1)); }
    constexpr Varnode shift_overflow(Varnode v, Varnode a) {
        const Varnode n = sign<1>(v);
        return differ(n, bit<1>(a, 0));
    }
    constexpr Varnode invert(Varnode f) { return out.make(OpCode::BoolNegate, 1, {f}); }
    constexpr Varnode both(Varnode f, Varnode g) { return test(OpCode::BoolAnd, f, g); }
    constexpr Varnode either(Varnode f, Varnode g) { return test(OpCode::BoolOr, f, g); }
    constexpr Varnode differ(Varnode f, Varnode g) { return test(OpCode::BoolXor, f, g); }
    static constexpr Varnode c() { return pcode_register::flag(0); }
    constexpr Varnode status(unsigned n) {
        return n == 7 ? user(UserOp::InterruptsEnabled, 1) : pcode_register::flag(n);
    }
    template <uint8_t kMask>
    constexpr void set_flags(const Status<Varnode>& f) {
        const std::array<Varnode, 6> by_bit{f.c, f.z, f.n, f.v, f.s, f.h};
        for (unsigned n = 0; n < by_bit.size(); n++) {
            if ((kMask >> n) & 1) {
                set(pcode_register::flag(n), by_bit[n]);
            }
        }
    }
    constexpr void set_t(Varnode a, unsigned n) { set(pcode_register::flag(6), bit<1>(a, n)); }
    constexpr void set_status(unsigned n, bool on) {
        if (n == 7) {
            tell(on ? UserOp::EnableInterrupts : UserOp::DisableInterrupts);
        } else {
            set(pcode_register::flag(n), known(on));
        }
    }

    // ---------------------------------------------------------------------------------- memory
    static constexpr Varnode number_of(UserOp what) { return pcode::constant(uint32_t(what), 4); }
    constexpr void tell(UserOp what) { out.add(OpCode::CallOther, {}, {number_of(what)}); }
    constexpr Varnode user(UserOp what, uint8_t size) { return out.make(OpCode::CallOther, size, {number_of(what)}); }

    constexpr Varnode in_data(Varnode offset) {
        return out.make(OpCode::CallOther, 4, {number_of(UserOp::Segment), pcode::constant(kDataPage, 2), offset});
    }
    // The registers that are data addresses too are registers.
    static constexpr Varnode at(uint16_t address) {
        return address < 0x20                           ? pcode_register::byte(address)
               : address == kSpl || address == kSph     ? pcode_register::byte(pcode_register::kSp + (address - kSpl))
                                                        : Varnode{pcode::Space::Ram, 1, kDataBase + address};
    }
    constexpr Varnode load(Varnode p, unsigned k) { return out.make(OpCode::Load, 1, {in_data(step(p, int(k)))}); }
    constexpr void store(Varnode p, unsigned k, Varnode v) { out.add(OpCode::Store, {}, {in_data(step(p, int(k))), v}); }
    constexpr Varnode load_at(uint16_t address) {
        return address == kSreg ? user(UserOp::ReadStatus, 1) : copy(at(address));
    }
    constexpr void store_at(uint16_t address, Varnode v) {
        if (address != kSreg) {
            set(at(address), v);
            return;
        }
        for (unsigned n = 0; n < 7; n++) {
            set(pcode_register::flag(n), bit<1>(v, n));
        }
        out.add(OpCode::CallOther, {}, {number_of(UserOp::WriteStatus), v});
    }
    constexpr void write_bit(uint16_t address, unsigned n, bool on) {
        const Varnode was = load_at(address);
        store_at(address, on ? either_bit(was, constant<1>(1u << n)) : both_bits(was, constant<1>(~(1u << n))));
    }
    constexpr Varnode load_flash(Varnode z) { return out.make(OpCode::Load, 1, {out.make(OpCode::IntZext, 4, {z})}); }
    static constexpr Varnode sp() { return pcode_register::word(pcode_register::kSp); }
    constexpr void push(Varnode v) {
        out.add(OpCode::Store, {}, {in_data(sp()), v});
        set(sp(), step(sp(), -1));
    }
    constexpr Varnode pop() {
        set(sp(), step(sp(), 1));
        return out.make(OpCode::Load, 1, {in_data(sp())});
    }

    // ---------------------------------------------------------------------------------- control
    static constexpr Varnode code(uint32_t word) { return {pcode::Space::Ram, 1, 2 * (word & kPcMask)}; }
    constexpr Varnode code_at(Varnode w) {  // (and not masked: a pointer to a function is no pointer with an & in it)
        return out.make(OpCode::IntLeft, 4, {out.make(OpCode::IntZext, 4, {w}), pcode::constant(1, 4)});
    }
    constexpr void go_if(uint32_t to, Varnode flag, bool when) {
        out.add(OpCode::CBranch, {}, {code(to), when ? flag : invert(flag)});
    }
    constexpr void branch(const Insn& in, Varnode flag, bool when) { go_if(next + in.k, flag, when); }
    constexpr void skip(const Insn&, Varnode flag, bool when) { go_if(skip_to, flag, when); }
    constexpr void jump(const Insn& in) { out.add(OpCode::Branch, {}, {code(target_of(in, next))}); }
    constexpr void jump_indirect(Varnode to) { out.add(OpCode::BranchInd, {}, {code_at(to)}); }
    constexpr void call(const Insn& in) {
        set(sp(), step(sp(), -2));
        if (in.op != Op::Rcall || in.k != 0) {
            out.add(OpCode::Call, {}, {code(target_of(in, next))});
        }
    }
    constexpr void call_indirect(Varnode to) {
        const Varnode at = code_at(to);
        set(sp(), step(sp(), -2));
        out.add(OpCode::CallInd, {}, {at});
    }
    constexpr void return_() { out.add(OpCode::Return, {}, {pcode_register::word(pcode_register::kReturn)}); }
};

// An instruction's P-code, at the word address `pc`, with the flash word that follows it, which a skip may step over;
// nothing for one that is not defined.
constexpr std::optional<pcode::Block> lift(uint32_t pc, const Insn& in, uint16_t following) {
    pcode::Block block;
    const uint32_t next = pc + in.words;
    PcodeDomain d{block, next, next + (two_words(following) ? 2 : 1)};
    if (perform(d, in)) {
        return block;
    }
    switch (in.op) {
        case Op::Reti: d.return_(); return block;
        case Op::Sleep: d.tell(UserOp::Sleep); return block;
        case Op::Break: d.tell(UserOp::Break); return block;
        case Op::Wdr: d.tell(UserOp::ResetWatchdog); return block;
        case Op::Spm: d.tell(UserOp::StoreFlash); return block;
        case Op::Illegal:
        case Op::Nop: case Op::Movw: case Op::Muls: case Op::Mulsu: case Op::Fmul: case Op::Fmuls: case Op::Fmulsu:
        case Op::Mul: case Op::Cpc: case Op::Sbc: case Op::Add: case Op::Cpse: case Op::Cp: case Op::Sub: case Op::Adc:
        case Op::And: case Op::Eor: case Op::Or: case Op::Mov: case Op::Cpi: case Op::Sbci: case Op::Subi:
        case Op::Ori: case Op::Andi: case Op::Ldi: case Op::Adiw: case Op::Sbiw: case Op::Com: case Op::Neg:
        case Op::Swap: case Op::Inc: case Op::Asr: case Op::Lsr: case Op::Ror: case Op::Dec: case Op::Bld:
        case Op::Bst: case Op::Ldd: case Op::Std: case Op::LdX: case Op::LdInc: case Op::LdDec: case Op::StX:
        case Op::StInc: case Op::StDec: case Op::Lds: case Op::Sts: case Op::Push: case Op::Pop: case Op::Lpm:
        case Op::LpmInc: case Op::In: case Op::Out: case Op::Sbi: case Op::Cbi: case Op::Sbic: case Op::Sbis:
        case Op::Rjmp: case Op::Rcall: case Op::Jmp: case Op::Call: case Op::Ijmp: case Op::Icall: case Op::Ret:
        case Op::Brbs: case Op::Brbc: case Op::Sbrc: case Op::Sbrs: case Op::Bset: case Op::Bclr:
            break;
    }
    return std::nullopt;
}

}  // namespace sim::avr
