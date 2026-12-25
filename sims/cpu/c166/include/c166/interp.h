// The domain in which a value is a number (semantics.h): what the interpreter runs, and, over a memory that is
// constexpr, what a static_assert does.
//
// Memory has read8, read16, write8, write16 at 24-bit addresses, and push and pop on the system stack.
#pragma once

#include <bit>
#include <cstdint>

#include "c166/core.h"
#include "c166/isa.h"
#include "c166/semantics.h"

namespace sim::c166 {

struct Truth {
    using Flag = bool;
    static constexpr bool known(bool f) { return f; }
    static constexpr bool invert(bool f) { return !f; }
    static constexpr bool both(bool f, bool g) { return f && g; }
    static constexpr bool either(bool f, bool g) { return f || g; }
    static constexpr bool differ(bool f, bool g) { return f != g; }
};

struct NumberFlags : Truth {
    uint16_t psw;
    explicit constexpr NumberFlags(uint16_t value) : psw(value) {}

    constexpr bool n() const { return (psw & psw::kN) != 0; }
    constexpr bool c() const { return (psw & psw::kC) != 0; }
    constexpr bool v() const { return (psw & psw::kV) != 0; }
    constexpr bool z() const { return (psw & psw::kZ) != 0; }
    constexpr bool e() const { return (psw & psw::kE) != 0; }
    constexpr bool user(unsigned k) const { return (psw & (psw::kUsr0 << k)) != 0; }
};

constexpr bool condition(uint8_t code, uint16_t flags) {
    const NumberFlags d(flags);
    return holds(d, code);
}

template <class Memory>
struct Interp : Truth {
    using Value = uint16_t;
    using Result = Sum<uint16_t, bool>;

    Memory& m;
    CpuState& s;

    constexpr Interp(Memory& memory, CpuState& state) : m(memory), s(state) {}

    template <unsigned S>
    static constexpr uint32_t kSign = 1u << (8 * S - 1);
    template <unsigned S>
    static constexpr uint32_t kTop = 2 * kSign<S>;  // (of 1 or 2 bytes)

    // ---------------------------------------------------------------------------------- operands
    template <unsigned S>
    constexpr uint16_t reg(unsigned r) const {
        return S == 1 ? uint16_t(uint8_t(s.r[r >> 1] >> (8 * (r & 1)))) : s.r[r];
    }
    template <unsigned S>
    constexpr void set_reg(unsigned r, uint16_t v) const {
        if constexpr (S == 1) {
            uint16_t& w = s.r[r >> 1];
            w = (r & 1) ? uint16_t((w & 0x00FF) | (v << 8)) : uint16_t((w & 0xFF00) | (v & 0xFF));
        } else {
            s.r[r] = v;
        }
    }
    constexpr uint32_t near(uint16_t a) const {
        switch (s.ext) {
            case ExtKind::None: break;
            case ExtKind::Page: return (uint32_t(s.ext_value & 0x3FF) << 14) | (a & 0x3FFF);
            case ExtKind::Segment: return (uint32_t(s.ext_value & 0xFF) << 16) | a;
        }
        return (uint32_t(s.dpp[a >> 14] & 0x3FF) << 14) | (a & 0x3FFF);
    }
    constexpr uint32_t near_at(uint16_t a) const { return near(a); }
    constexpr uint32_t near_indexed(unsigned r, uint16_t offset) const { return near(uint16_t(s.r[r] + offset)); }
    static constexpr uint32_t direct(uint32_t address) { return address; }
    static constexpr uint16_t step(uint16_t a, uint32_t by) { return uint16_t(a + by); }
    template <unsigned S>
    constexpr uint16_t load(uint32_t address) const {
        return S == 1 ? uint16_t(m.read8(address)) : m.read16(address);
    }
    template <unsigned S>
    constexpr void store(uint32_t address, uint16_t v) const {
        if constexpr (S == 1) {
            m.write8(address, uint8_t(v));
        } else {
            m.write16(address, v);
        }
    }
    template <unsigned S>
    constexpr uint16_t read(const Operand& o) const {
        return read_operand<S>(*this, o, s.ext_regs);
    }
    template <unsigned S>
    constexpr void write(const Operand& o, uint16_t v) const {
        write_operand<S>(*this, o, s.ext_regs, v);
    }

    // ---------------------------------------------------------------------------------- arithmetic
    template <unsigned S>
    static constexpr uint16_t constant(uint32_t v) {
        return uint16_t(v & (kTop<S> - 1));
    }
    template <unsigned S>
    static constexpr Result add(uint16_t a, uint16_t b, bool carry = false) {
        const uint32_t sum = uint32_t(a) + b + (carry ? 1 : 0);
        const uint16_t r = constant<S>(sum);
        return {r, sum >= kTop<S>, ((a ^ r) & (b ^ r) & kSign<S>) != 0};
    }
    template <unsigned S>
    static constexpr Result subtract(uint16_t a, uint16_t b, bool borrow = false) {
        const uint32_t difference = uint32_t(a) - b - (borrow ? 1 : 0);
        const uint16_t r = constant<S>(difference);
        return {r, difference >= kTop<S>, ((a ^ b) & (a ^ r) & kSign<S>) != 0};
    }
    template <unsigned S>
    static constexpr Result compare(uint16_t a, uint16_t b) {
        return subtract<S>(a, b);
    }
    template <unsigned S>
    static constexpr uint16_t both_bits(uint16_t a, uint16_t b) { return a & b; }
    template <unsigned S>
    static constexpr uint16_t either_bit(uint16_t a, uint16_t b) { return a | b; }
    template <unsigned S>
    static constexpr uint16_t one_bit(uint16_t a, uint16_t b) { return a ^ b; }
    template <unsigned S>
    static constexpr uint16_t complement(uint16_t a) { return constant<S>(~uint32_t(a)); }
    static constexpr uint16_t zero_extend(uint16_t b) { return b; }
    static constexpr uint16_t sign_extend(uint16_t b) { return uint16_t(int8_t(b)); }

    template <Op kOp>
    static constexpr uint16_t shifted(uint16_t a, unsigned n) {
        static_assert(kOp == Op::Shl || kOp == Op::Shr || kOp == Op::Ashr || kOp == Op::Rol || kOp == Op::Ror);
        return kOp == Op::Shl    ? uint16_t(a << n)
               : kOp == Op::Shr  ? uint16_t(a >> n)
               : kOp == Op::Ashr ? uint16_t(int16_t(a) >> n)
               : kOp == Op::Rol  ? std::rotl(a, int(n))
                                 : std::rotr(a, int(n));
    }
    template <Op kOp>
    constexpr Shifted<uint16_t, uint32_t> shifted_by(uint16_t a, const Operand& by) const {
        const unsigned n = read<2>(by) & 15u;
        const bool left = kOp == Op::Shl || kOp == Op::Rol;
        return {shifted<kOp>(a, n), left ? uint32_t(a) << n : (uint32_t(a) << 16) >> n};
    }
    static constexpr uint32_t multiply(bool is_signed, uint16_t a, uint16_t b) {
        return is_signed ? uint32_t(int32_t(int16_t(a)) * int16_t(b)) : uint32_t(a) * b;
    }
    static constexpr uint16_t low(uint32_t p) { return uint16_t(p); }
    static constexpr uint16_t high(uint32_t p) { return uint16_t(p >> 16); }
    // MDC's MDRIU: they are in use
    constexpr void set_md(uint16_t l, uint16_t h) const {
        s.mdl = l;
        s.mdh = h;
        s.mdc |= 0x10;
    }
    // The result of a division that overflows is not defined; here MD is left as it was.
    template <bool kLong, bool kSigned>
    constexpr Divided<uint16_t, bool> divide(const Operand& by) const {
        const uint16_t divisor = read<2>(by);
        const uint32_t md = (uint32_t(s.mdh) << 16) | s.mdl;
        const int64_t dividend = kSigned ? (kLong ? int32_t(md) : int16_t(s.mdl)) : int64_t(kLong ? md : s.mdl);
        const int64_t d = kSigned ? int16_t(divisor) : int64_t(divisor);
        const int64_t quotient = d == 0 ? 0 : dividend / d;
        if (d == 0 || quotient > (kSigned ? 0x7FFF : 0xFFFF) || quotient < -0x8000) {
            return {s.mdl, s.mdh, true};
        }
        return {uint16_t(quotient), uint16_t(dividend % d), false};
    }
    static constexpr bool defined(bool overflow, bool f) { return !overflow && f; }
    static constexpr uint16_t leading(uint16_t v) { return v == 0 ? uint16_t{0} : uint16_t(std::countl_zero(v)); }
    static constexpr uint16_t bit_value(uint16_t w, unsigned n) { return uint16_t((w >> n) & 1); }
    constexpr uint16_t read_bit(const Operand& o, unsigned n) const { return bit_value(read<2>(o), n); }
    static constexpr uint16_t with_bit(uint16_t w, unsigned n, uint16_t v) {
        return uint16_t((w & ~(1u << n)) | (uint32_t(v) << n));
    }

    // ---------------------------------------------------------------------------------- flags
    template <unsigned S>
    static constexpr bool zero(uint32_t v) { return v == 0; }
    template <unsigned S>
    static constexpr bool sign(uint32_t v) { return (v & kSign<S>) != 0; }
    template <unsigned S>
    static constexpr bool least(uint16_t v) { return v == kSign<S>; }
    static constexpr bool any(uint32_t v, uint32_t mask) { return (v & mask) != 0; }
    static constexpr bool wide(uint32_t p) { return int32_t(p) != int16_t(p); }
    static constexpr bool bit(uint32_t v, unsigned n) { return ((v >> n) & 1) != 0; }
    constexpr bool n() const { return NumberFlags(s.psw).n(); }
    constexpr bool c() const { return NumberFlags(s.psw).c(); }
    constexpr bool v() const { return NumberFlags(s.psw).v(); }
    constexpr bool z() const { return NumberFlags(s.psw).z(); }
    constexpr bool e() const { return NumberFlags(s.psw).e(); }
    constexpr bool user(unsigned k) const { return NumberFlags(s.psw).user(k); }
    constexpr void set_flags(bool n, bool c, bool v, bool z, bool e) const {
        s.psw = uint16_t((s.psw & ~psw::kFlags) | (n ? psw::kN : 0) | (c ? psw::kC : 0) | (v ? psw::kV : 0) |
                         (z ? psw::kZ : 0) | (e ? psw::kE : 0));
    }
    constexpr void set_nze(bool n, bool z, bool e) const {
        s.psw = uint16_t((s.psw & ~(psw::kN | psw::kZ | psw::kE)) | (n ? psw::kN : 0) | (z ? psw::kZ : 0) |
                         (e ? psw::kE : 0));
    }

    // ---------------------------------------------------------------------------------- control: s.pc is past the insn
    constexpr void branch(const Insn& in, bool taken) const {
        if (taken) {
            go(in.target);
        }
    }
    constexpr void branch_changing(const Insn& in, bool taken, uint16_t v) const {
        if (taken) {
            write<2>(in.a, v);
            go(in.target);
        }
    }
    constexpr void go(uint16_t offset) const { s.pc = (s.pc & 0xFF'0000) | offset; }
    constexpr void jump_far(const Insn& in) const { s.pc = (uint32_t(in.segment) << 16) | in.target; }
    constexpr void jump_indirect(const Insn&, bool taken, uint16_t to) const {
        if (taken) {
            go(to);
        }
    }
    constexpr void call_near(const Insn& in, bool taken) const { call_indirect(in, taken, in.target); }
    constexpr void call_indirect(const Insn&, bool taken, uint16_t to) const {
        if (taken) {
            m.push(uint16_t(s.pc));
            go(to);
        }
    }
    constexpr void return_near() const { go(m.pop() & 0xFFFE); }
    constexpr void call_far(const Insn& in) const {
        m.push(uint16_t(s.pc >> 16));
        m.push(uint16_t(s.pc));
        s.pc = (uint32_t(in.segment) << 16) | in.target;
    }
    constexpr void return_far() const {
        const uint16_t offset = m.pop();
        const uint16_t segment = m.pop();
        s.pc = (uint32_t(segment & 0xFF) << 16) | (offset & 0xFFFEu);
    }
    constexpr void push(uint16_t v) const { m.push(v); }
    constexpr uint16_t pop() const { return m.pop(); }
};

}  // namespace sim::c166
