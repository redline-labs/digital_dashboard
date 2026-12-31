// The domain in which a value is a P-code varnode (semantics.h): what an instruction is to the decompiler.
//
// Memory is flat, and an address is 16 bits. X, A and B are side by side and in that order, for then A:B is D and X:D is
// where CodeWarrior's compiler has a long, big endian as memory is.
//
// The flags are registers of their own. The CCR as a byte is a user operation, read_status() and write_status(), which is
// how a program saves the interrupt mask and puts it back; writing it sets the flags too.
//
// The return address is the register `retaddr`. A call moves SP by its size, for that is where the arguments behind it are
// counted from, and has the caller's SP back when it returns.
//
// Of CALL only the form with an address and a page has P-code, and that calls the address: whether that page is the one
// there is for Program to say. The fuzzy logic has none.
#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <utility>

#include "common/pcode.h"
#include "hcs12/isa.h"
#include "hcs12/semantics.h"

namespace sim::hcs12 {

// What a call pushes: the return address, and for CALL the page to go back to.
inline constexpr int kNearFrame = 2, kFarFrame = 3;

// The register space.
namespace pcode_register {
inline constexpr uint32_t kX = 0, kD = 2, kA = 2, kB = 3, kY = 4, kSp = 6, kPc = 8, kReturn = 10, kFlags = 0x10;
constexpr pcode::Varnode byte(uint32_t offset) {
    return {pcode::Space::Register, 1, offset};
}
constexpr pcode::Varnode word(uint32_t offset) {
    return {pcode::Space::Register, 2, offset};
}
constexpr pcode::Varnode flag(unsigned n) {  // by its bit in the CCR
    return byte(kFlags + n);
}
// C, V, Z, N and H: what a program calculates with
inline constexpr std::array<unsigned, 5> kFlagBits{0, 1, 2, 3, 5};
}  // namespace pcode_register

// The user operations, by the numbers language.h gives names to.
enum class UserOp : uint8_t {
    EnableInterrupts, DisableInterrupts, ReadStatus, WriteStatus, SoftwareInterrupt, Trap, Stop, Wait, Background,
};

struct PcodeDomain {
    using Varnode = pcode::Varnode;
    using OpCode = pcode::OpCode;
    using Result = Sum<Varnode, Varnode>;

    pcode::Block& out;

    // ---------------------------------------------------------------------------------- registers
    static constexpr Varnode place_of(Reg r) {
        namespace at = pcode_register;
        switch (r) {
            case Reg::A: return at::byte(at::kA);
            case Reg::B: return at::byte(at::kB);
            case Reg::D: return at::word(at::kD);
            case Reg::X: return at::word(at::kX);
            case Reg::Y: return at::word(at::kY);
            case Reg::Sp: return at::word(at::kSp);
            case Reg::Ccr: case Reg::Tmp: case Reg::Pc: break;
        }
        return {};
    }
    // Copied: what is read stays what it was when the register is written.
    constexpr Varnode copy(Varnode v) { return out.make(OpCode::Copy, v.size, {v}); }
    constexpr void set_place(Varnode to, Varnode v) { out.add(OpCode::Copy, to, {v}); }
    constexpr Varnode get(Reg r) {
        const Varnode at = place_of(r);
        return r == Reg::Ccr ? user(UserOp::ReadStatus, 1) : at.size == 0 ? constant<2>(0) : copy(at);
    }
    constexpr void set(Reg r, Varnode v) {
        const Varnode at = place_of(r);
        if (r == Reg::Ccr) {
            for (const unsigned n : pcode_register::kFlagBits) {
                set_place(pcode_register::flag(n), bit<1>(v, n));
            }
            out.add(OpCode::CallOther, {}, {number_of(UserOp::WriteStatus), v});
        } else if (at.size != 0) {
            set_place(at, v);
        }
    }
    static constexpr Varnode pc_after(const Insn& in) { return constant<2>(in.next); }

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
        const Result first = add<S>(a, b);
        const Result second = add<S>(first.value, widened<S>(carry));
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
        const Result first = subtract<S>(a, b);
        const Varnode passed = test(OpCode::BoolAnd, test(OpCode::IntEqual, a, b), borrow);
        const Result second = subtract<S>(first.value, widened<S>(borrow));
        return {second.value, either(first.carry, passed), half<S>(a, b, second.value),
                differ(first.overflow, second.overflow)};
    }
    constexpr Varnode both_bits(Varnode a, Varnode b) { return out.make(OpCode::IntAnd, a.size, {a, b}); }
    constexpr Varnode either_bit(Varnode a, Varnode b) { return out.make(OpCode::IntOr, a.size, {a, b}); }
    constexpr Varnode one_bit(Varnode a, Varnode b) {
        return b == constant<1>(0xFF) ? out.make(OpCode::IntNegate, 1, {a}) : out.make(OpCode::IntXor, a.size, {a, b});
    }
    template <unsigned S>
    constexpr Varnode step(Varnode v, int by) {
        const Varnode n = constant<S>(uint32_t(by));
        return by == 0 ? v : v.is_const() ? constant<S>(v.offset + n.offset) : out.make(OpCode::IntAdd, S, {v, n});
    }
    template <Op kOp, unsigned S>
    constexpr Varnode shifted(Varnode v) {
        constexpr bool kLeft = kOp == Op::Asl || kOp == Op::Rol;
        const Varnode r = out.make(kLeft ? OpCode::IntLeft : kOp == Op::Asr ? OpCode::IntSRight : OpCode::IntRight, S,
                                   {v, constant<1>(1)});
        if constexpr (kOp == Op::Rol) {
            return either_bit(r, widened<S>(status(ccr::kC)));
        } else if constexpr (kOp == Op::Ror) {
            return either_bit(r, out.make(OpCode::IntLeft, S, {widened<S>(status(ccr::kC)), constant<1>(8 * S - 1)}));
        } else {
            return r;
        }
    }
    template <unsigned S>
    constexpr Varnode widened(Varnode v) { return v.size == S ? v : out.make(OpCode::IntZext, S, {v}); }
    template <unsigned S>
    constexpr Varnode sign_extended(Varnode v) { return v.size == S ? v : out.make(OpCode::IntSext, S, {v}); }
    // (of bytes in 16 bits, which is all that MUL has)
    constexpr Varnode multiply(Varnode a, Varnode b) {
        if (a.size == 1) {
            const Varnode wide = widened<2>(a);
            return out.make(OpCode::IntMult, 2, {wide, widened<2>(b)});
        }
        const Varnode wide = widened<4>(a);
        return out.make(OpCode::IntMult, 4, {wide, widened<4>(b)});
    }
    constexpr Varnode multiply_signed(Varnode a, Varnode b) {
        const Varnode wide = sign_extended<4>(a);
        return out.make(OpCode::IntMult, 4, {wide, sign_extended<4>(b)});
    }
    // (where there is no quotient or it does not fit, the registers are not what the interpreter leaves in them)
    template <Op kOp>
    constexpr Division<Varnode, Varnode> divide(Varnode top, Varnode w, Varnode by) {
        constexpr bool kSigned = kOp == Op::Idivs || kOp == Op::Edivs;
        constexpr uint8_t kSize = kOp == Op::Idiv || kOp == Op::Idivs ? 2 : 4;
        const Varnode dividend = kSize == 2 ? w : kOp == Op::Fdiv ? joined_words(w, constant<2>(0)) : joined_words(top, w);
        const Varnode divisor = kSigned ? sign_extended<kSize>(by) : widened<kSize>(by);
        const Varnode quotient = out.make(kSigned ? OpCode::IntSDiv : OpCode::IntDiv, kSize, {dividend, divisor});
        const Varnode remainder = out.make(kSigned ? OpCode::IntSRem : OpCode::IntRem, kSize, {dividend, divisor});
        const Varnode q = low_word(quotient);
        Varnode overflow = known(false);
        if constexpr (kOp == Op::Fdiv) {
            overflow = invert(test(OpCode::IntLess, w, by));
        } else if constexpr (kOp == Op::Ediv) {
            overflow = test(OpCode::IntLess, constant<4>(0xFFFF), quotient);
        } else if constexpr (kOp == Op::Edivs) {
            overflow = test(OpCode::IntNotEqual, quotient, sign_extended<4>(q));
        } else if constexpr (kOp == Op::Idivs) {
            overflow = test(OpCode::BoolAnd, test(OpCode::IntEqual, w, constant<2>(0x8000)),
                            test(OpCode::IntEqual, by, constant<2>(0xFFFF)));
        }
        return {q, low_word(remainder), {known(false), sign<2>(q), zero<2>(q), overflow, zero<2>(by)}};
    }
    constexpr Varnode chosen(Varnode f, Varnode a, Varnode b) {
        const Varnode r = copy(a);
        out.add(OpCode::CBranch, {}, {constant<4>(2), f});  // over the next one
        out.add(OpCode::Copy, r, {b});
        return r;
    }
    constexpr Varnode part(Varnode v, uint8_t size, uint32_t from) {
        return out.make(OpCode::SubPiece, size, {v, pcode::constant(from, 4)});
    }
    constexpr Varnode high(Varnode w) { return part(w, 1, 1); }
    constexpr Varnode low(Varnode w) { return part(w, 1, 0); }
    constexpr Varnode joined(Varnode h, Varnode l) { return out.make(OpCode::Piece, 2, {h, l}); }
    constexpr Varnode joined_words(Varnode h, Varnode l) { return out.make(OpCode::Piece, 4, {h, l}); }
    constexpr Varnode extended(Varnode v) { return sign_extended<2>(v); }
    constexpr Varnode high_word(Varnode l) { return part(l, 2, 2); }
    constexpr Varnode low_word(Varnode l) { return l.size == 2 ? l : part(l, 2, 0); }
    constexpr Result adjusted(Varnode a, Varnode half, Varnode carry) {
        const Varnode high = either(carry, test(OpCode::IntLess, constant<1>(0x99), a));
        const Varnode low = either(half, test(OpCode::IntLess, constant<1>(9), both_bits(a, constant<1>(0x0F))));
        const Varnode sixty = out.make(OpCode::IntMult, 1, {high, constant<1>(0x60)});
        const Result r = add<1>(a, either_bit(sixty, out.make(OpCode::IntMult, 1, {low, constant<1>(6)})));
        return {r.value, high, r.half, r.overflow};
    }
    template <unsigned S>
    constexpr Interpolation<Varnode, Varnode> between(Varnode from, Varnode to, Varnode part_of) {
        const Varnode first = widened<4>(from);
        const Varnode difference = out.make(OpCode::IntSub, 4, {widened<4>(to), first});
        const Varnode rise = out.make(OpCode::IntMult, 4, {difference, widened<4>(part_of)});
        const Varnode sum = out.make(OpCode::IntAdd, 4, {first, out.make(OpCode::IntSRight, 4, {rise, constant<1>(8)})});
        return {part(sum, S, 0), bit<4>(rise, 7)};
    }

    // ---------------------------------------------------------------------------------- flags
    static constexpr Varnode known(bool f) { return pcode::constant(f ? 1 : 0, 1); }
    template <unsigned S>
    constexpr Varnode zero(Varnode v) { return test(OpCode::IntEqual, v, constant<S>(0)); }
    template <unsigned S>
    constexpr Varnode sign(Varnode v) { return test(OpCode::IntSLess, v, constant<S>(0)); }
    template <unsigned S>
    constexpr Varnode bit(Varnode v, unsigned n) {
        return test(OpCode::IntNotEqual, out.make(OpCode::IntAnd, S, {v, constant<S>(1u << n)}), constant<S>(0));
    }
    constexpr Varnode invert(Varnode f) { return out.make(OpCode::BoolNegate, 1, {f}); }
    constexpr Varnode either(Varnode f, Varnode g) { return test(OpCode::BoolOr, f, g); }
    constexpr Varnode differ(Varnode f, Varnode g) { return test(OpCode::BoolXor, f, g); }
    static constexpr Varnode status(uint8_t mask) { return pcode_register::flag(unsigned(std::countr_zero(mask))); }
    constexpr void set_flags(uint8_t mask, const Status<Varnode>& f) {
        const std::array<std::pair<uint8_t, Varnode>, 5> flags{
            {{ccr::kC, f.c}, {ccr::kV, f.v}, {ccr::kZ, f.z}, {ccr::kN, f.n}, {ccr::kH, f.h}}};
        for (const auto& [one, value] : flags) {
            if ((mask & one) != 0) {
                set_place(status(one), value);
            }
        }
    }
    constexpr void mask_interrupts() { tell(UserOp::DisableInterrupts); }

    // ---------------------------------------------------------------------------------- memory
    static constexpr Varnode number_of(UserOp what) { return pcode::constant(uint32_t(what), 4); }
    constexpr void tell(UserOp what) { out.add(OpCode::CallOther, {}, {number_of(what)}); }
    constexpr Varnode user(UserOp what, uint8_t size) { return out.make(OpCode::CallOther, size, {number_of(what)}); }

    static constexpr Varnode ram(uint32_t address, uint8_t size) { return {pcode::Space::Ram, size, address}; }
    template <unsigned S>
    constexpr Varnode load(Varnode at) {
        return at.is_const() ? copy(ram(at.offset, S)) : out.make(OpCode::Load, S, {at});
    }
    template <unsigned S>
    constexpr void store(Varnode at, Varnode v) {
        if (at.is_const()) {
            set_place(ram(at.offset, S), v);
        } else {
            out.add(OpCode::Store, {}, {at, v});
        }
    }

    // ---------------------------------------------------------------------------------- control
    constexpr void branch(const Insn& in, Varnode flag, bool when) {
        const Varnode to = ram(in.target, 1);
        if (!flag.is_const()) {
            out.add(OpCode::CBranch, {}, {to, when ? flag : invert(flag)});
        } else if ((flag.offset != 0) == when) {
            out.add(OpCode::Branch, {}, {to});
        }
    }
    constexpr void jump(Varnode to) { go(OpCode::Branch, OpCode::BranchInd, to); }
    constexpr void call(Varnode to, int pushed = kNearFrame) {
        const Varnode sp = place_of(Reg::Sp);
        set_place(sp, step<2>(sp, -pushed));
        go(OpCode::Call, OpCode::CallInd, to);
    }
    constexpr void go(OpCode direct, OpCode indirect, Varnode to) {
        out.add(to.is_const() ? direct : indirect, {}, {to.is_const() ? ram(to.offset, 1) : to});
    }
    constexpr void return_() { out.add(OpCode::Return, {}, {pcode_register::word(pcode_register::kReturn)}); }
};

// An instruction's P-code; nothing for one that has none.
constexpr std::optional<pcode::Block> lift(const Insn& in) {
    pcode::Block block;
    PcodeDomain d{block};
    switch (in.op) {
        case Op::Jsr: d.call(semantics::address(d, in, in.src)); return block;
        case Op::Bsr: d.call(d.constant<2>(in.target)); return block;
        case Op::Call:
            if (in.src.mode != Mode::Extended) {
                return std::nullopt;
            }
            d.call(d.constant<2>(in.src.value), kFarFrame);
            return block;
        case Op::Rts: case Op::Rtc: case Op::Rti: d.return_(); return block;
        case Op::Swi: d.tell(UserOp::SoftwareInterrupt); return block;
        case Op::Trap: d.tell(UserOp::Trap); return block;
        case Op::Stop: d.tell(UserOp::Stop); return block;
        case Op::Wai: d.tell(UserOp::Wait); return block;
        case Op::Bgnd: d.tell(UserOp::Background); return block;
        case Op::Andcc:
            if (in.mask == uint8_t(~ccr::kI)) {  // CLI
                d.tell(UserOp::EnableInterrupts);
                return block;
            }
            break;
        case Op::Brset:
            if (std::has_single_bit(in.mask)) {  // the bit is set, rather than none of them is clear
                const auto m = semantics::operand<1>(d, in, in.src);
                d.branch(in, d.zero<1>(d.both_bits(m, d.constant<1>(in.mask))), false);
                return block;
            }
            break;
        case Op::Mem: case Op::Rev: case Op::Revw: case Op::Wav: case Op::Wavr:
            return std::nullopt;
        case Op::Nop: case Op::Bra: case Op::Brn: case Op::Bhi: case Op::Bls: case Op::Bcc: case Op::Bcs: case Op::Bne:
        case Op::Beq: case Op::Bvc: case Op::Bvs: case Op::Bpl: case Op::Bmi: case Op::Bge: case Op::Blt: case Op::Bgt:
        case Op::Ble: case Op::Dbeq: case Op::Dbne: case Op::Tbeq: case Op::Tbne: case Op::Ibeq: case Op::Ibne:
        case Op::Brclr: case Op::Jmp: case Op::Ld:
        case Op::St: case Op::Add: case Op::Adc: case Op::Sub: case Op::Sbc: case Op::Cmp: case Op::And: case Op::Bit:
        case Op::Eor: case Op::Or: case Op::Maxr: case Op::Minr: case Op::Maxm: case Op::Minm: case Op::Lea:
        case Op::Psh: case Op::Pul: case Op::Tfr: case Op::Exg: case Op::Inr: case Op::Der: case Op::Neg: case Op::Com:
        case Op::Inc: case Op::Dec: case Op::Lsr: case Op::Rol: case Op::Ror: case Op::Asr: case Op::Asl: case Op::Clr:
        case Op::Tst: case Op::Bset: case Op::Bclr: case Op::Lsrd: case Op::Asld: case Op::Mov: case Op::Mul:
        case Op::Emul: case Op::Emuls: case Op::Idiv: case Op::Idivs: case Op::Fdiv: case Op::Ediv: case Op::Edivs:
        case Op::Emacs: case Op::Daa: case Op::Tbl: case Op::Etbl: case Op::Orcc:
            break;
    }
    perform(d, in);
    return block;
}

}  // namespace sim::hcs12
