// The domain in which a value is a P-code varnode (semantics.h): what an instruction is to the decompiler.
//
// The decompiler sees one instruction at a time and no machine state, so what the core looks up when it runs is
// settled here from a LiftContext: the page pointers, which a program sets once, and the EXT sequence in force. What
// has no exact form that makes C is approximated:
//
//   - a pointer in a register goes through one page (`near_page`), not the one its top bits choose;
//   - [Rr + base] is a table at `base` indexed by Rr: the sum is assumed to stay in the base's page.
//
//   - MDC does not tell that MD is in use;
//   - a division that overflows changes MD.
//
// The flags are registers of their own, and there is no PSW for them to be in. Its bits can be read, set and cleared
// one at a time, which is what programs do with it; PSW as a word is not lifted.
//
// The stack is the system stack at SP, but a call leaves it alone: the return address is the register `retaddr`.
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "c166/core.h"
#include "c166/isa.h"
#include "c166/semantics.h"
#include "common/pcode.h"

namespace sim::c166 {

// The register space. A byte register is its half of the word, and the flags are registers of their own.
namespace pcode_register {
inline constexpr uint32_t kIp = 0x20, kMdl = 0x24, kMdh = 0x26, kSp = 0x28, kCp = 0x2A, kMdc = 0x2C, kDpp0 = 0x30,
                          kExtPage = 0x40, kReturn = 0x44, kN = 0x50, kC = 0x51, kV = 0x52, kZ = 0x53, kE = 0x54,
                          kUsr0 = 0x55;
constexpr pcode::Varnode word(uint32_t offset) {
    return {pcode::Space::Register, 2, offset};
}
constexpr pcode::Varnode flag(uint32_t offset) {
    return {pcode::Space::Register, 1, offset};
}
}  // namespace pcode_register

// The user operations, by the numbers language.h gives names to: segment(page, offset) = page << 14 | (offset & 3FFFh),
// and what an instruction does to the machine rather than to a value.
enum class UserOp : uint8_t {
    Segment, EnableInterrupts, DisableInterrupts, SetPswField, Idle, PowerDown, Reset, ServiceWatchdog, DisableWatchdog,
    EnableWatchdog, EndOfInitialization, SoftwareBreak,
};
inline constexpr uint32_t kSegmentOp = uint32_t(UserOp::Segment);
constexpr uint32_t segment(uint32_t page, uint32_t offset) {
    return (page << 14) + (offset & 0x3FFF);
}

struct LiftContext {
    std::array<uint16_t, 4> dpp{0, 1, 2, 3};
    uint16_t near_page = 3;
    ExtKind ext = ExtKind::None;
    bool ext_regs = false;
    // the EXT's page or segment; none: it came from a register, and is in `extpage`
    std::optional<uint16_t> ext_value;
    bool operator==(const LiftContext&) const = default;
};

constexpr bool is_psw(const Operand& o, const LiftContext& context) {
    switch (o.mode) {
        case Mode::Sfr: return sfr_address(o.v, context.ext_regs) == sfr::kPsw;
        case Mode::BitWord: return bit_word_address(o.v, context.ext_regs) == sfr::kPsw;
        case Mode::Mem: return (o.v & 0x3FFE) == (sfr::kPsw & 0x3FFE);  // (whatever the page)
        case Mode::None: case Mode::Reg: case Mode::Imm: case Mode::Ind: case Mode::IndInc: case Mode::IndDec:
        case Mode::IndOff:
            return false;
    }
    return false;
}
constexpr bool names_psw(const Insn& in, const LiftContext& context) {
    return is_psw(in.a, context) || is_psw(in.b, context);
}
// The register that is a bit of PSW, if it is a flag.
constexpr std::optional<pcode::Varnode> psw_flag(unsigned n) {
    using namespace pcode_register;
    switch (1u << n) {
        case psw::kN: return flag(pcode_register::kN);
        case psw::kC: return flag(pcode_register::kC);
        case psw::kV: return flag(pcode_register::kV);
        case psw::kZ: return flag(pcode_register::kZ);
        case psw::kE: return flag(pcode_register::kE);
        case psw::kUsr0: return flag(pcode_register::kUsr0);
        case psw::kUsr1: return flag(pcode_register::kUsr0 + 1);
        default: return std::nullopt;
    }
}

struct PcodeDomain {
    using Varnode = pcode::Varnode;
    using OpCode = pcode::OpCode;
    using Value = Varnode;
    using Flag = Varnode;
    using Result = Sum<Varnode, Varnode>;
    struct Address {
        Varnode v;
        bool fixed = false;  // the operand itself, not a pointer to it
    };

    pcode::Block& out;
    const LiftContext& context;
    uint32_t pc;    // the instruction's
    uint32_t next;  // and the one after it

    // ---------------------------------------------------------------------------------- operands
    // Copied: what is read stays what it was when the register is written.
    template <unsigned S>
    constexpr Varnode reg(unsigned r) {
        return out.make(OpCode::Copy, S, {{pcode::Space::Register, S, S == 1 ? r : 2 * r}});
    }
    template <unsigned S>
    constexpr void set_reg(unsigned r, Varnode v) {
        out.add(OpCode::Copy, {pcode::Space::Register, S, S == 1 ? r : 2 * r}, {v});
    }
    constexpr Address far(Varnode page, Varnode offset) {
        return {out.make(OpCode::CallOther, 4, {pcode::constant(kSegmentOp, 4), page, offset})};
    }
    constexpr Varnode extended(Varnode v) {
        return v.is_const() ? pcode::constant(v.offset, 4) : out.make(OpCode::IntZext, 4, {v});
    }
    constexpr Varnode ext_value() const {
        return context.ext_value ? pcode::constant(*context.ext_value, 2)
                                 : pcode_register::word(pcode_register::kExtPage);
    }
    constexpr Address near(Varnode a) {
        switch (context.ext) {
            case ExtKind::None: break;
            case ExtKind::Page: return far(ext_value(), a);
            case ExtKind::Segment:
                return {out.make(OpCode::IntAdd, 4,
                                 {out.make(OpCode::IntLeft, 4, {extended(ext_value()), pcode::constant(16, 4)}), extended(a)})};
        }
        return far(pcode::constant(context.near_page, 2), a);
    }
    // Where an address in the instruction leads; none: only the EXT's register knows.
    constexpr std::optional<uint32_t> resolved(uint16_t a) const {
        switch (context.ext) {
            case ExtKind::None: break;
            case ExtKind::Page:
                return context.ext_value ? std::optional(segment(*context.ext_value, a)) : std::nullopt;
            case ExtKind::Segment:
                return context.ext_value ? std::optional((uint32_t(*context.ext_value & 0xFF) << 16) | a) : std::nullopt;
        }
        return segment(context.dpp[a >> 14], a);
    }
    constexpr Address near_at(uint16_t a) {
        const auto to = resolved(a);
        return to ? direct(*to) : near(pcode::constant(a, 2));
    }
    // Either a pointer and the offset of a field, which may be negative, or a table at `offset` and an index.
    constexpr Address near_indexed(unsigned r, uint16_t offset) {
        const bool paged = context.ext == ExtKind::Page;
        const uint32_t size = paged ? 0x4000 : 0x1'0000;
        const uint32_t within = offset & (size - 1);
        const bool negative = within >= size - 0x100;  // (no table is there: these are the registers)
        const auto base = resolved(offset);
        if (context.ext == ExtKind::None && (negative || offset < 0x4000)) {
            // the sum first, as the CPU does it: only so does the decompiler know a variable on the user stack
            return near(step(reg<2>(r), offset));
        }
        if (!base || negative) {
            return {out.make(OpCode::IntAdd, 4,
                             {near(reg<2>(r)).v, pcode::constant(negative ? within - size : within, 4)})};
        }
        return {out.make(OpCode::IntAdd, 4, {extended(reg<2>(r)), pcode::constant(*base, 4)})};
    }
    // The CPU's own registers are registers, and ZEROS and ONES are numbers.
    static constexpr Address direct(uint32_t address) {
        using namespace pcode_register;
        const uint32_t half = address & 1;
        const auto at = [half](uint32_t offset) { return Address{{pcode::Space::Register, 2, offset + half}, true}; };
        switch (address & ~1u) {
            case sfr::kZeros: return {pcode::constant(0, 2), true};
            case sfr::kOnes: return {pcode::constant(0xFFFF, 2), true};
            case sfr::kDpp0: case sfr::kDpp0 + 2: case sfr::kDpp0 + 4: case sfr::kDpp3:
                return at(kDpp0 + ((address & ~1u) - sfr::kDpp0));
            case sfr::kMdh: return at(kMdh);
            case sfr::kMdl: return at(kMdl);
            case sfr::kMdc: return at(kMdc);
            case sfr::kCp: return at(kCp);
            case sfr::kSp: return at(kSp);
            default: return {{pcode::Space::Ram, 2, address}, true};
        }
    }
    constexpr Varnode step(Varnode a, uint32_t by) {
        return out.make(OpCode::IntAdd, 2, {a, pcode::constant(by, 2)});
    }
    static constexpr Varnode sized(Varnode v, uint8_t size) {
        return v.is_const() ? pcode::constant(v.offset, size) : Varnode{v.space, size, v.offset};
    }
    template <unsigned S>
    constexpr Varnode load(const Address& a) {
        return a.fixed ? out.make(OpCode::Copy, S, {sized(a.v, S)}) : out.make(OpCode::Load, S, {a.v});
    }
    template <unsigned S>
    constexpr void store(const Address& a, Varnode v) {
        if (!a.fixed) {
            out.add(OpCode::Store, {}, {a.v, v});
        } else if (!a.v.is_const()) {
            out.add(OpCode::Copy, sized(a.v, S), {v});
        }
    }
    template <unsigned S>
    constexpr Varnode read(const Operand& o) {
        return read_operand<S>(*this, o, context.ext_regs);
    }
    template <unsigned S>
    constexpr void write(const Operand& o, Varnode v) {
        write_operand<S>(*this, o, context.ext_regs, v);
    }

    // ---------------------------------------------------------------------------------- arithmetic
    template <unsigned S>
    static constexpr Varnode constant(uint32_t v) {
        return pcode::constant(v, S);
    }
    constexpr Varnode test(OpCode code, Varnode a, Varnode b) { return out.make(code, 1, {a, b}); }
    template <unsigned S>
    constexpr Result add(Varnode a, Varnode b) {
        const Varnode carry = test(OpCode::IntCarry, a, b);
        const Varnode overflow = test(OpCode::IntSCarry, a, b);
        return {out.make(OpCode::IntAdd, S, {a, b}), carry, overflow};
    }
    template <unsigned S>
    constexpr Result add(Varnode a, Varnode b, Varnode carry) {
        const Result first = add<S>(a, b);
        const Result second = add<S>(first.value, number<S>(carry));
        return {second.value, either(first.carry, second.carry), differ(first.overflow, second.overflow)};
    }
    template <unsigned S>
    constexpr Result subtract(Varnode a, Varnode b) {
        const Varnode borrow = test(OpCode::IntLess, a, b);
        const Varnode overflow = test(OpCode::IntSBorrow, a, b);
        return {out.make(OpCode::IntSub, S, {a, b}), borrow, overflow};
    }
    template <unsigned S>
    constexpr Result subtract(Varnode a, Varnode b, Varnode borrow) {
        const Result first = subtract<S>(a, b);
        // (a == b and a borrow, rather than a second comparison: the form the decompiler knows a long compare by)
        const Varnode passed = both(test(OpCode::IntEqual, a, b), borrow);
        const Result second = subtract<S>(first.value, number<S>(borrow));
        return {second.value, either(first.carry, passed), differ(first.overflow, second.overflow)};
    }
    template <unsigned S>
    constexpr Result compare(Varnode a, Varnode b) {
        return subtract<S>(a, b);
    }
    template <unsigned S>
    constexpr Varnode both_bits(Varnode a, Varnode b) { return out.make(OpCode::IntAnd, S, {a, b}); }
    template <unsigned S>
    constexpr Varnode either_bit(Varnode a, Varnode b) { return out.make(OpCode::IntOr, S, {a, b}); }
    template <unsigned S>
    constexpr Varnode one_bit(Varnode a, Varnode b) { return out.make(OpCode::IntXor, S, {a, b}); }
    template <unsigned S>
    constexpr Varnode complement(Varnode a) { return out.make(OpCode::IntNegate, S, {a}); }
    constexpr Varnode zero_extend(Varnode b) { return out.make(OpCode::IntZext, 2, {b}); }
    constexpr Varnode sign_extend(Varnode b) { return out.make(OpCode::IntSext, 2, {b}); }
    template <Op kOp>
    static constexpr OpCode shift_code() {
        return kOp == Op::Shl || kOp == Op::Rol ? OpCode::IntLeft : kOp == Op::Ashr ? OpCode::IntSRight : OpCode::IntRight;
    }
    template <Op kOp>
    constexpr Varnode shifted(Varnode a, unsigned n) {
        const Varnode v = out.make(shift_code<kOp>(), 2, {a, constant<2>(n)});
        if constexpr (kOp == Op::Rol || kOp == Op::Ror) {
            const OpCode back = kOp == Op::Rol ? OpCode::IntRight : OpCode::IntLeft;
            return out.make(OpCode::IntOr, 2, {v, out.make(back, 2, {a, constant<2>(16 - n)})});
        }
        return v;
    }
    template <Op kOp>
    constexpr Shifted<Varnode, Varnode> shifted_by(Varnode a, const Operand& by) {
        const Varnode n = both_bits<2>(read<2>(by), constant<2>(15));
        Varnode v = out.make(shift_code<kOp>(), 2, {a, n});
        if constexpr (kOp == Op::Rol || kOp == Op::Ror) {
            const OpCode back = kOp == Op::Rol ? OpCode::IntRight : OpCode::IntLeft;
            v = either_bit<2>(v, out.make(back, 2, {a, out.make(OpCode::IntSub, 2, {constant<2>(16), n})}));
        }
        if constexpr (kOp == Op::Shl || kOp == Op::Rol) {
            return {v, out.make(OpCode::IntLeft, 4, {extended(a), n})};
        }
        return {v, out.make(OpCode::IntRight, 4, {out.make(OpCode::IntLeft, 4, {extended(a), pcode::constant(16, 4)}), n})};
    }
    constexpr Varnode multiply(bool is_signed, Varnode a, Varnode b) {
        const OpCode extend = is_signed ? OpCode::IntSext : OpCode::IntZext;
        return out.make(OpCode::IntMult, 4, {out.make(extend, 4, {a}), out.make(extend, 4, {b})});
    }
    constexpr Varnode low(Varnode p) { return out.make(OpCode::SubPiece, 2, {p, pcode::constant(0, 4)}); }
    constexpr Varnode high(Varnode p) { return out.make(OpCode::SubPiece, 2, {p, pcode::constant(2, 4)}); }
    constexpr void set_md(Varnode l, Varnode h) {
        out.add(OpCode::Copy, pcode_register::word(pcode_register::kMdl), {l});
        out.add(OpCode::Copy, pcode_register::word(pcode_register::kMdh), {h});
    }
    template <bool kLong, bool kSigned>
    constexpr Divided<Varnode, Varnode> divide(const Operand& operand) {
        const Varnode by = read<2>(operand);
        const Varnode mdl = pcode_register::word(pcode_register::kMdl);
        const Varnode mdh = pcode_register::word(pcode_register::kMdh);
        const OpCode quotient = kSigned ? OpCode::IntSDiv : OpCode::IntDiv;
        const OpCode remainder = kSigned ? OpCode::IntSRem : OpCode::IntRem;
        const Varnode by_zero = zero<2>(by);
        if constexpr (!kLong) {
            const Varnode q = out.make(quotient, 2, {mdl, by});
            const Varnode r = out.make(remainder, 2, {mdl, by});
            if constexpr (kSigned) {  // -8000h / -1
                const Varnode highest = both(least<2>(mdl), test(OpCode::IntEqual, by, constant<2>(0xFFFF)));
                return {q, r, either(by_zero, highest)};
            }
            return {q, r, by_zero};
        }
        const Varnode md = out.make(OpCode::Piece, 4, {mdh, mdl});
        const Varnode wide_by = out.make(kSigned ? OpCode::IntSext : OpCode::IntZext, 4, {by});
        const Varnode q = out.make(quotient, 4, {md, wide_by});
        const Varnode r = out.make(remainder, 4, {md, wide_by});
        const Varnode too_big = kSigned ? wide(q) : any(q, 0xFFFF'0000);
        return {low(q), low(r), either(by_zero, too_big)};
    }
    static constexpr Varnode defined(Varnode, Varnode f) { return f; }
    // (all 16 bits of a zero are in front of a one that is not there, and 16 & 15 is the CPU's answer)
    constexpr Varnode leading(Varnode v) {
        return both_bits<2>(out.make(OpCode::LzCount, 2, {v}), constant<2>(15));
    }
    constexpr Varnode bit_value(Varnode w, unsigned n) {
        return both_bits<2>(n == 0 ? w : out.make(OpCode::IntRight, 2, {w, constant<2>(n)}), constant<2>(1));
    }
    constexpr Varnode read_bit(const Operand& o, unsigned n) {
        if (is_psw(o, context)) {
            return number<2>(*psw_flag(n));  // (lift() has made sure there is one)
        }
        return bit_value(read<2>(o), n);
    }
    constexpr Varnode with_bit(Varnode w, unsigned n, Varnode v) {
        return either_bit<2>(both_bits<2>(w, constant<2>(0xFFFFu & ~(1u << n))),
                             n == 0 ? v : out.make(OpCode::IntLeft, 2, {v, constant<2>(n)}));
    }
    // a flag as a number
    template <unsigned S>
    constexpr Varnode number(Varnode flag) {
        return S == 1 ? flag : out.make(OpCode::IntZext, S, {flag});
    }

    // ---------------------------------------------------------------------------------- flags
    template <unsigned S>
    constexpr Varnode zero(Varnode v) { return test(OpCode::IntEqual, v, constant<S>(0)); }
    template <unsigned S>
    constexpr Varnode sign(Varnode v) { return test(OpCode::IntSLess, v, constant<S>(0)); }
    template <unsigned S>
    constexpr Varnode least(Varnode v) { return test(OpCode::IntEqual, v, constant<S>(S == 1 ? 0x80 : 0x8000)); }
    constexpr Varnode bit(Varnode v, unsigned n) {
        return any(v, 1u << n);
    }
    constexpr Varnode any(Varnode v, uint32_t mask) {
        if (mask == 0) {
            return known(false);
        }
        const Varnode masked = out.make(OpCode::IntAnd, v.size, {v, pcode::constant(mask, v.size)});
        return invert(test(OpCode::IntEqual, masked, pcode::constant(0, v.size)));
    }
    constexpr Varnode wide(Varnode p) {
        return invert(test(OpCode::IntEqual, p, out.make(OpCode::IntSext, 4, {low(p)})));
    }
    static constexpr Varnode known(bool f) { return pcode::constant(f ? 1 : 0, 1); }
    constexpr Varnode invert(Varnode f) {
        return f.is_const() ? known(f.offset == 0) : out.make(OpCode::BoolNegate, 1, {f});
    }
    constexpr Varnode both(Varnode f, Varnode g) { return test(OpCode::BoolAnd, f, g); }
    constexpr Varnode either(Varnode f, Varnode g) { return test(OpCode::BoolOr, f, g); }
    constexpr Varnode differ(Varnode f, Varnode g) { return test(OpCode::BoolXor, f, g); }
    static constexpr Varnode n() { return pcode_register::flag(pcode_register::kN); }
    static constexpr Varnode c() { return pcode_register::flag(pcode_register::kC); }
    static constexpr Varnode v() { return pcode_register::flag(pcode_register::kV); }
    static constexpr Varnode z() { return pcode_register::flag(pcode_register::kZ); }
    static constexpr Varnode e() { return pcode_register::flag(pcode_register::kE); }
    static constexpr Varnode user(unsigned k) { return pcode_register::flag(pcode_register::kUsr0 + k); }
    constexpr void set_flags(Varnode n, Varnode c, Varnode v, Varnode z, Varnode e) {
        out.add(OpCode::Copy, this->c(), {c});
        out.add(OpCode::Copy, this->v(), {v});
        set_nze(n, z, e);
    }
    constexpr void set_nze(Varnode n, Varnode z, Varnode e) {
        out.add(OpCode::Copy, this->n(), {n});
        out.add(OpCode::Copy, this->z(), {z});
        out.add(OpCode::Copy, this->e(), {e});
    }

    // ---------------------------------------------------------------------------------- control and the stack
    static constexpr Varnode code(uint32_t address) { return {pcode::Space::Ram, 1, address}; }
    constexpr void branch(const Insn& in, Varnode taken) {
        const Varnode to = code((pc & 0xFF'0000) | in.target);
        if (taken.is_const()) {
            if (taken.offset != 0) {
                out.add(OpCode::Branch, {}, {to});
            }
            return;
        }
        out.add(OpCode::CBranch, {}, {to, taken});
    }
    // The bit is as it should be on either way out, so it is stored before anyone asks which.
    constexpr void branch_changing(const Insn& in, Varnode taken, Varnode v) {
        write<2>(in.a, v);
        branch(in, taken);
    }
    constexpr void jump_far(const Insn& in) {
        out.add(OpCode::Branch, {}, {code((uint32_t(in.segment) << 16) | in.target)});
    }
    constexpr void skip_unless(Varnode taken) {
        if (!taken.is_const() || taken.offset == 0) {
            out.add(OpCode::CBranch, {}, {code(next), invert(taken)});
        }
    }
    constexpr Varnode in_segment(Varnode offset) {
        return out.make(OpCode::IntAdd, 4, {extended(offset), pcode::constant(pc & 0xFF'0000, 4)});
    }
    constexpr void jump_indirect(const Insn&, Varnode taken, Varnode to) {
        skip_unless(taken);
        out.add(OpCode::BranchInd, {}, {in_segment(to)});
    }
    constexpr void call_near(const Insn& in, Varnode called) {
        skip_unless(called);
        out.add(OpCode::Call, {}, {code((pc & 0xFF'0000) | in.target)});
    }
    constexpr void call_indirect(const Insn&, Varnode called, Varnode to) {
        skip_unless(called);
        out.add(OpCode::CallInd, {}, {in_segment(to)});
    }
    constexpr void return_near() { return_far(); }
    constexpr void call_far(const Insn& in) {
        out.add(OpCode::Call, {}, {code((uint32_t(in.segment) << 16) | in.target)});
    }
    constexpr void return_far() {
        out.add(OpCode::Return, {}, {pcode_register::word(pcode_register::kReturn)});
    }
    // SP as a pointer. Through the segment operation, because that is how the decompiler knows a stack slot from a
    // store to anywhere; page 3, because the stack is in the memory from C000h.
    constexpr Address on_stack() {
        return far(pcode::constant(3, 2), pcode_register::word(pcode_register::kSp));
    }
    constexpr void push(Varnode v) {
        const Varnode sp = pcode_register::word(pcode_register::kSp);
        out.add(OpCode::Copy, sp, {step(sp, 0xFFFE)});
        out.add(OpCode::Store, {}, {on_stack().v, v});
    }
    constexpr Varnode pop() {
        const Varnode sp = pcode_register::word(pcode_register::kSp);
        const Varnode v = out.make(OpCode::Load, 2, {on_stack().v});
        out.add(OpCode::Copy, sp, {step(sp, 2)});
        return v;
    }
};

constexpr void tell(pcode::Block& out, UserOp what) {
    out.add(pcode::OpCode::CallOther, {}, {pcode::constant(uint32_t(what), 4)});
}

// An instruction that changes PSW: false if it does more than set or clear bits that can be named. What it does to the
// flags is undone when PSW is stored, but for the bit it is about.
constexpr bool lift_psw_change(pcode::Block& out, const Insn& in) {
    using enum pcode::OpCode;
    if (in.op == Op::Bset || in.op == Op::Bclr) {
        const unsigned n = in.aux & 15u;
        if ((1u << n) == psw::kIen) {
            tell(out, in.op == Op::Bset ? UserOp::EnableInterrupts : UserOp::DisableInterrupts);
            return true;
        }
        if (const auto flag = psw_flag(n)) {
            out.add(Copy, *flag, {pcode::constant(in.op == Op::Bset ? 1 : 0, 1)});
            return true;
        }
        return false;
    }
    if (in.op == Op::Bfld && ((in.b.v | in.target) & 0x00FF) == 0) {  // the register bank, or the priority
        out.add(CallOther, {}, {pcode::constant(uint32_t(UserOp::SetPswField), 4), pcode::constant(in.b.v, 2),
                                pcode::constant(in.target, 2)});
        return true;
    }
    return false;
}

// Whether PSW is only asked for one of its flags.
constexpr bool tests_psw_flag(const Insn& in, const LiftContext& context) {
    switch (in.op) {
        case Op::Bmov: case Op::Bmovn: case Op::Band: case Op::Bor: case Op::Bxor: case Op::Bcmp:
            return !is_psw(in.a, context) && psw_flag(in.aux >> 4).has_value();
        case Op::Add: case Op::Addc: case Op::Sub: case Op::Subc: case Op::Cmp: case Op::Xor: case Op::And:
        case Op::Or: case Op::Mov: case Op::MovBz: case Op::MovBs: case Op::Neg: case Op::Cpl: case Op::CmpAdd:
        case Op::Shl: case Op::Shr: case Op::Rol: case Op::Ror: case Op::Ashr: case Op::Mul: case Op::Mulu:
        case Op::Div: case Op::Divu: case Op::Divl: case Op::Divlu: case Op::Prior: case Op::Bclr: case Op::Bset:
        case Op::Bfld: case Op::Jmpr: case Op::Jmpa: case Op::Jmpi: case Op::Jmps: case Op::Jb: case Op::Jnb:
        case Op::Calla: case Op::Calli: case Op::Callr: case Op::Calls: case Op::Ret: case Op::Rets: case Op::Push:
        case Op::Pop: case Op::Nop: case Op::Jbc: case Op::Jnbs: case Op::Scxt: case Op::Illegal: case Op::Mac:
        case Op::Pcall: case Op::Trap: case Op::Retp: case Op::Reti: case Op::Ext: case Op::Idle: case Op::Pwrdn:
        case Op::Srst: case Op::Srvwdt: case Op::Diswdt: case Op::Enwdt: case Op::Einit: case Op::Sbrk:
            return false;
    }
    return false;
}

// What an instruction is to the machine rather than to a value: false for the others.
constexpr bool lift_system(pcode::Block& out, const Insn& in) {
    switch (in.op) {
        case Op::Ext:  // what it covers has it in the context; only a page in a register is kept
            if (in.ext != ExtKind::None && in.b.mode == Mode::Reg) {
                out.add(pcode::OpCode::Copy, pcode_register::word(pcode_register::kExtPage),
                        {pcode_register::word(2u * in.b.r)});
            }
            return true;
        case Op::Reti:
            out.add(pcode::OpCode::Return, {}, {pcode_register::word(pcode_register::kReturn)});
            return true;
        case Op::Idle: tell(out, UserOp::Idle); return true;
        case Op::Pwrdn: tell(out, UserOp::PowerDown); return true;
        case Op::Srst: tell(out, UserOp::Reset); return true;
        case Op::Srvwdt: tell(out, UserOp::ServiceWatchdog); return true;
        case Op::Diswdt: tell(out, UserOp::DisableWatchdog); return true;
        case Op::Enwdt: tell(out, UserOp::EnableWatchdog); return true;
        case Op::Einit: tell(out, UserOp::EndOfInitialization); return true;
        case Op::Sbrk: tell(out, UserOp::SoftwareBreak); return true;
        case Op::Illegal: case Op::Mac: case Op::Pcall: case Op::Trap: case Op::Retp:
        case Op::Add: case Op::Addc: case Op::Sub: case Op::Subc: case Op::Cmp: case Op::Xor: case Op::And:
        case Op::Or: case Op::Mov: case Op::MovBz: case Op::MovBs: case Op::Neg: case Op::Cpl: case Op::CmpAdd:
        case Op::Shl: case Op::Shr: case Op::Rol: case Op::Ror: case Op::Ashr: case Op::Mul: case Op::Mulu:
        case Op::Div: case Op::Divu: case Op::Divl: case Op::Divlu: case Op::Prior: case Op::Bclr: case Op::Bset:
        case Op::Bmov: case Op::Bmovn: case Op::Band: case Op::Bor: case Op::Bxor: case Op::Bcmp: case Op::Bfld:
        case Op::Jmpr: case Op::Jmpa: case Op::Jmpi: case Op::Jmps: case Op::Jb: case Op::Jnb: case Op::Calla:
        case Op::Calli: case Op::Callr: case Op::Calls: case Op::Ret: case Op::Rets: case Op::Push: case Op::Pop:
        case Op::Nop: case Op::Jbc: case Op::Jnbs: case Op::Scxt:
            return false;
    }
    return false;
}

// An instruction's P-code; nothing for one that is not described (MAC, TRAP, PCALL, RETP, PSW as a word).
constexpr std::optional<pcode::Block> lift(uint32_t pc, const Insn& in, const LiftContext& context) {
    pcode::Block block;
    if (lift_system(block, in)) {
        return block;
    }
    if (names_psw(in, context) && !tests_psw_flag(in, context)) {
        return lift_psw_change(block, in) ? std::optional(block) : std::nullopt;
    }
    PcodeDomain d{block, context, pc, (pc & 0xFF'0000) | uint16_t(pc + 2u * in.words)};
    if (!perform(d, in)) {
        return std::nullopt;
    }
    return block;
}

}  // namespace sim::c166
