// The domain in which a value is a number (semantics.h): what the interpreter runs, and, over a memory that is
// constexpr, what a static_assert does.
//
// Memory has read(address) and write(address, value), of bytes; and accessed(address, size, whether it writes), if it wants
// to know of what is accessed at once.
#pragma once

#include <cstdint>

#include "hcs12/cpu_state.h"
#include "hcs12/isa.h"
#include "hcs12/semantics.h"

namespace sim::hcs12 {

template <class Memory>
struct Interp {
    using Value = uint32_t;
    using Result = Sum<uint32_t, bool>;

    Memory& m;
    CpuState& s;

    template <unsigned S>
    static constexpr uint32_t kSign = 1u << (8 * S - 1);
    template <unsigned S>
    static constexpr uint32_t kMask = kSign<S> + (kSign<S> - 1);

    // ---------------------------------------------------------------------------------- registers
    constexpr Value get(Reg r) const {
        switch (r) {
            case Reg::A: return s.a();
            case Reg::B: return s.b();
            case Reg::Ccr: return s.ccr;
            case Reg::D: return s.d;
            case Reg::X: return s.x;
            case Reg::Y: return s.y;
            case Reg::Sp: return s.sp;
            case Reg::Tmp: case Reg::Pc: break;
        }
        return 0;
    }
    constexpr void set(Reg r, Value v) const {
        switch (r) {
            case Reg::A: s.set_a(uint8_t(v)); return;
            case Reg::B: s.set_b(uint8_t(v)); return;
            case Reg::Ccr: set_ccr(uint8_t(v)); return;
            case Reg::D: s.d = uint16_t(v); return;
            case Reg::X: s.x = uint16_t(v); return;
            case Reg::Y: s.y = uint16_t(v); return;
            case Reg::Sp: s.sp = uint16_t(v); return;
            case Reg::Tmp: case Reg::Pc: return;
        }
    }
    static constexpr Value pc_after(const Insn& in) { return in.next; }

    // ---------------------------------------------------------------------------------- arithmetic
    template <unsigned S>
    static constexpr Value constant(uint32_t v) { return v & kMask<S>; }
    template <unsigned S>
    [[gnu::always_inline]] static constexpr Result add(Value a, Value b, bool carry = false) {
        const uint64_t sum = uint64_t{a} + b + (carry ? 1 : 0);
        const auto r = uint32_t(sum) & kMask<S>;
        return {r, sum > kMask<S>, ((a ^ b ^ r) & 0x10) != 0, ((a ^ r) & (b ^ r) & kSign<S>) != 0};
    }
    template <unsigned S>
    [[gnu::always_inline]] static constexpr Result subtract(Value a, Value b, bool borrow = false) {
        const uint64_t taken = uint64_t{b} + (borrow ? 1 : 0);
        const auto r = uint32_t(a - taken) & kMask<S>;
        return {r, a < taken, ((a ^ b ^ r) & 0x10) != 0, ((a ^ b) & (a ^ r) & kSign<S>) != 0};
    }
    static constexpr Value both_bits(Value a, Value b) { return a & b; }
    static constexpr Value either_bit(Value a, Value b) { return a | b; }
    static constexpr Value one_bit(Value a, Value b) { return a ^ b; }
    template <unsigned S>
    static constexpr Value step(Value v, int by) { return constant<S>(v + uint32_t(by)); }
    template <Op kOp, unsigned S>
    constexpr Value shifted(Value v) const {
        const bool carried = (kOp == Op::Ror || kOp == Op::Rol) && s.flag(ccr::kC);
        if constexpr (kOp == Op::Asl || kOp == Op::Rol) {
            return constant<S>((v << 1) | (carried ? 1 : 0));
        } else {
            return (v >> 1) | (kOp == Op::Asr ? v & kSign<S> : 0) | (carried ? kSign<S> : 0);
        }
    }
    static constexpr Value multiply(Value a, Value b) { return a * b; }
    static constexpr Value multiply_signed(Value a, Value b) { return uint32_t(int32_t(int16_t(a)) * int16_t(b)); }
    // "Undefined" in the manual is here: N and Z of the quotient's register, V clear.
    template <Op kOp>
    constexpr Division<Value, bool> divide(Value top, Value w, Value by) const {
        const auto none = [&](Value quotient, bool overflow) {
            return Division<Value, bool>{quotient, w, {false, (quotient & 0x8000) != 0, quotient == 0, overflow, by == 0}};
        };
        const auto fits = [](Value quotient, Value remainder) {
            return Division<Value, bool>{constant<2>(quotient), constant<2>(remainder),
                                         {false, (quotient & 0x8000) != 0, constant<2>(quotient) == 0, false, false}};
        };
        if constexpr (kOp == Op::Idiv) {
            return by == 0 ? none(0xFFFF, false) : fits(w / by, w % by);
        } else if constexpr (kOp == Op::Fdiv) {  // V: the divisor is not above the dividend
            return by <= w ? none(0xFFFF, true) : fits((w << 16) / by, (w << 16) % by);
        } else if constexpr (kOp == Op::Idivs) {
            const int32_t a = int16_t(w);
            const int32_t b = int16_t(by);
            if (b == 0) {
                return none(by, false);
            }
            return a == -0x8000 && b == -1 ? none(by, true) : fits(uint32_t(a / b), uint32_t(a % b));
        } else if constexpr (kOp == Op::Ediv) {
            const uint32_t a = (top << 16) | w;
            return by == 0 ? none(top, false) : a / by > 0xFFFF ? none(top, true) : fits(a / by, a % by);
        } else {
            const int64_t a = int32_t((top << 16) | w);
            const int64_t b = int16_t(by);
            if (b == 0) {
                return none(top, false);
            }
            return a / b > 0x7FFF || a / b < -0x8000 ? none(top, true) : fits(uint32_t(a / b), uint32_t(a % b));
        }
    }
    static constexpr Value chosen(bool f, Value a, Value b) { return f ? a : b; }
    static constexpr Value high(Value w) { return w >> 8; }
    static constexpr Value low(Value w) { return w & 0xFF; }
    static constexpr Value joined(Value h, Value l) { return (h << 8) | l; }
    static constexpr Value extended(Value v) { return constant<2>(uint32_t(int32_t(int8_t(v)))); }
    static constexpr Value high_word(Value l) { return l >> 16; }
    static constexpr Value low_word(Value l) { return l & 0xFFFF; }
    // The correction makes the sum of two BCD numbers one again.
    static constexpr Result adjusted(Value a, bool half, bool carry) {
        const bool high = carry || a > 0x99;
        const Result r = add<1>(a, (half || (a & 0x0F) > 9 ? 0x06u : 0u) | (high ? 0x60u : 0u));
        return {r.value, high, r.half, r.overflow};
    }
    template <unsigned S>
    static constexpr Interpolation<Value, bool> between(Value from, Value to, Value part) {
        const int32_t rise = (int32_t(to) - int32_t(from)) * int32_t(part);  // in 256ths, rounded down
        return {constant<S>(from + uint32_t(rise >> 8)), (rise & 0x80) != 0};
    }

    // ---------------------------------------------------------------------------------- flags
    static constexpr bool known(bool f) { return f; }
    template <unsigned S>
    static constexpr bool zero(Value v) { return v == 0; }
    template <unsigned S>
    static constexpr bool sign(Value v) { return (v & kSign<S>) != 0; }
    template <unsigned S>
    static constexpr bool bit(Value v, unsigned n) { return ((v >> n) & 1) != 0; }
    static constexpr bool either(bool f, bool g) { return f || g; }
    static constexpr bool differ(bool f, bool g) { return f != g; }
    constexpr bool status(uint8_t mask) const { return s.flag(mask); }
    constexpr void set_flags(uint8_t mask, const Status<bool>& f) const {
        const auto bits = uint8_t((f.h ? ccr::kH : 0) | (f.n ? ccr::kN : 0) | (f.z ? ccr::kZ : 0) | (f.v ? ccr::kV : 0) |
                                  (f.c ? ccr::kC : 0));
        s.ccr = uint8_t((s.ccr & ~mask) | (bits & mask));
    }
    constexpr void mask_interrupts() const { s.ccr |= ccr::kI; }
    // Software may clear X and not set it.
    constexpr void set_ccr(uint8_t v) const {
        const bool masked = s.flag(ccr::kI);
        s.ccr = uint8_t(v & (s.ccr | uint8_t(~ccr::kX)));
        s.irq_inhibit = s.irq_inhibit || (masked && !s.flag(ccr::kI));
    }

    // ---------------------------------------------------------------------------------- memory
    template <unsigned S>
    [[gnu::always_inline]] constexpr Value load(Value at) const {
        if constexpr (requires { m.accessed(uint16_t{}, S, false); }) {
            m.accessed(uint16_t(at), S, false);
        }
        Value v = 0;
        for (unsigned k = 0; k < S; k++) {
            v = (v << 8) | m.read(uint16_t(at + k));
        }
        return v;
    }
    template <unsigned S>
    [[gnu::always_inline]] constexpr void store(Value at, Value v) const {
        if constexpr (requires { m.accessed(uint16_t{}, S, true); }) {
            m.accessed(uint16_t(at), S, true);
        }
        for (unsigned k = 0; k < S; k++) {
            m.write(uint16_t(at + k), uint8_t(v >> (8 * (S - 1 - k))));
        }
    }

    // ---------------------------------------------------------------------------------- control: s.pc is past the insn
    constexpr void branch(const Insn& in, bool flag, bool when) const {
        if (flag == when) {
            s.pc = in.target;
            s.cycles += in.taken;
        }
    }
    constexpr void jump(Value to) const { s.pc = uint16_t(to); }
};
template <class Memory>
Interp(Memory&, CpuState&) -> Interp<Memory>;

}  // namespace sim::hcs12
