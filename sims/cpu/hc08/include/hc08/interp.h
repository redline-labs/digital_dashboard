// The domain in which a value is a number (semantics.h): what the interpreter runs, and, over a memory that is
// constexpr, what a static_assert does.
//
// Memory has read(address), write(address, value) and irq_pin(), the level of the IRQ pin.
#pragma once

#include <cstdint>

#include "hc08/cpu_state.h"
#include "hc08/isa.h"
#include "hc08/semantics.h"

namespace sim::hc08 {

template <class Memory>
struct Interp {
    using Result = Sum<uint16_t, bool>;

    Memory& m;
    CpuState& s;

    template <unsigned S>
    static constexpr uint32_t kSign = 1u << (8 * S - 1);
    template <unsigned S>
    static constexpr uint32_t kTop = 2 * kSign<S>;  // (of 1 or 2 bytes)

    // ---------------------------------------------------------------------------------- registers
    constexpr uint16_t a() const { return s.a; }
    constexpr uint16_t x() const { return s.x(); }
    constexpr uint16_t h() const { return s.h(); }
    constexpr uint16_t hx() const { return s.hx; }
    constexpr uint16_t sp() const { return s.sp; }
    constexpr void set_a(uint16_t v) const { s.a = uint8_t(v); }
    constexpr void set_x(uint16_t v) const { s.set_x(uint8_t(v)); }
    constexpr void set_h(uint16_t v) const { s.set_h(uint8_t(v)); }
    constexpr void set_hx(uint16_t v) const { s.hx = v; }
    constexpr void set_sp(uint16_t v) const { s.sp = v; }

    // ---------------------------------------------------------------------------------- arithmetic
    template <unsigned S>
    static constexpr uint16_t constant(uint32_t v) {
        return uint16_t(v & (kTop<S> - 1));
    }
    template <unsigned S>
    static constexpr Result result(uint32_t full, uint32_t halves, uint32_t signs) {
        const uint16_t r = constant<S>(full);
        return {r, full >= kTop<S>, ((halves ^ r) & 0x10) != 0, (signs & kSign<S>) != 0};
    }
    template <unsigned S>
    [[gnu::always_inline]] static constexpr Result add(uint16_t a, uint16_t b, bool carry = false) {
        const uint32_t sum = uint32_t(a) + b + (carry ? 1 : 0);
        return result<S>(sum, a ^ b, (a ^ sum) & (b ^ sum));
    }
    template <unsigned S>
    [[gnu::always_inline]] static constexpr Result subtract(uint16_t a, uint16_t b, bool borrow = false) {
        const uint32_t difference = uint32_t(a) - b - (borrow ? 1 : 0);
        return result<S>(difference, a ^ b, (uint32_t(a) ^ b) & (a ^ difference));
    }
    static constexpr uint16_t both_bits(uint16_t a, uint16_t b) { return a & b; }
    static constexpr uint16_t either_bit(uint16_t a, uint16_t b) { return a | b; }
    static constexpr uint16_t one_bit(uint16_t a, uint16_t b) { return a ^ b; }
    static constexpr uint16_t complement(uint16_t a) { return a ^ 0xFF; }
    static constexpr uint16_t swapped(uint16_t a) { return uint8_t((a << 4) | (a >> 4)); }
    template <unsigned S>
    static constexpr uint16_t step(uint16_t v, int by) {
        return constant<S>(uint32_t(v + by));
    }
    template <Op kOp>
    constexpr uint16_t shifted(uint16_t v) const {
        constexpr bool kLeft = kOp == Op::Lsl || kOp == Op::Rol;
        const bool carried = (kOp == Op::Ror || kOp == Op::Rol) && s.flag(ccr::kC);
        return kLeft ? uint8_t((v << 1) | (carried ? 1 : 0))
                     : uint16_t((v >> 1) | (kOp == Op::Asr ? v & 0x80 : 0) | (carried ? 0x80 : 0));
    }
    static constexpr uint16_t multiply(uint16_t a, uint16_t b) { return uint16_t(a * b); }
    // A quotient that does not fit, or none: A and H stay as they are.
    [[gnu::always_inline]] constexpr Division<uint16_t, bool> divide(uint16_t w, uint16_t by) const {
        if (by == 0 || w / by > 0xFF) {
            return {a(), h(), false, true};
        }
        const auto q = uint16_t(w / by);
        return {q, uint16_t(w % by), q == 0, false};
    }
    static constexpr uint16_t times(bool f, uint8_t number) { return f ? number : 0; }
    static constexpr uint16_t high(uint16_t w) { return w >> 8; }
    static constexpr uint16_t low(uint16_t w) { return uint8_t(w); }
    static constexpr uint16_t joined(uint16_t h, uint16_t l) { return uint16_t((h << 8) | l); }

    // ---------------------------------------------------------------------------------- flags
    static constexpr bool known(bool f) { return f; }
    template <unsigned S>
    static constexpr bool zero(uint16_t v) { return v == 0; }
    template <unsigned S>
    static constexpr bool sign(uint16_t v) { return (v & kSign<S>) != 0; }
    template <unsigned S>
    static constexpr bool bit(uint16_t v, unsigned n) { return ((v >> n) & 1) != 0; }
    static constexpr bool equal(uint16_t a, uint16_t b) { return a == b; }
    static constexpr bool above(uint16_t a, uint8_t number) { return a > number; }
    static constexpr bool either(bool f, bool g) { return f || g; }
    static constexpr bool differ(bool f, bool g) { return f != g; }
    constexpr bool status(unsigned n) const { return bit<1>(s.ccr, n); }
    constexpr bool irq_pin() const { return m.irq_pin(); }
    template <uint8_t kMask>
    constexpr void set_flags(const Status<bool>& f) const {
        const auto bits = uint8_t((f.h ? ccr::kH : 0) | (f.v ? ccr::kV : 0) | (f.n ? ccr::kN : 0) | (f.z ? ccr::kZ : 0) |
                                  (f.c ? ccr::kC : 0));
        s.ccr = uint8_t((s.ccr & ~kMask) | (bits & kMask));
    }
    constexpr void mask_interrupts(bool on) const { set_ccr(uint16_t(on ? s.ccr | ccr::kI : s.ccr & ~ccr::kI)); }
    constexpr uint16_t ccr() const { return s.ccr | hc08::ccr::kOnes; }
    constexpr void set_ccr(uint16_t v) const {
        const bool masked = s.flag(ccr::kI);
        s.ccr = uint8_t(v | ccr::kOnes);
        if (masked && !s.flag(ccr::kI)) {
            s.irq_inhibit = true;
        }
    }

    // ---------------------------------------------------------------------------------- memory
    // (inline, as are calls and returns: a function would take `this`, and an engine would then store the references
    // above before every instruction)
    [[gnu::always_inline]] constexpr uint16_t load(uint16_t at) const { return m.read(at); }
    [[gnu::always_inline]] constexpr void store(uint16_t at, uint16_t v) const { m.write(at, uint8_t(v)); }
    [[gnu::always_inline]] constexpr uint16_t load_word(uint16_t at) const {
        const uint16_t h = load(at);
        return joined(h, load(uint16_t(at + 1)));
    }
    [[gnu::always_inline]] constexpr void store_word(uint16_t at, uint16_t v) const {
        store(at, high(v));
        store(uint16_t(at + 1), v);
    }
    [[gnu::always_inline]] constexpr void push(uint16_t v) const {
        store(s.sp, v);
        s.sp = uint16_t(s.sp - 1);
    }
    [[gnu::always_inline]] constexpr uint16_t pull() const {
        s.sp = uint16_t(s.sp + 1);
        return load(s.sp);
    }

    // ---------------------------------------------------------------------------------- control: s.pc is past the insn
    constexpr void branch(const Insn& in, bool flag, bool when) const {
        if (flag == when) {
            s.pc = target_of(in, s.pc);
        }
    }
    constexpr void jump(uint16_t to) const { s.pc = to; }
    [[gnu::always_inline]] constexpr void push_pc() const {
        push(low(s.pc));
        push(high(s.pc));
    }
    [[gnu::always_inline]] constexpr void call(uint16_t to) const {
        push_pc();
        s.pc = to;
    }
    [[gnu::always_inline]] constexpr void call_to(const Insn& in) const { call(target_of(in, s.pc)); }
    [[gnu::always_inline]] constexpr void return_() const {
        const uint16_t h = pull();
        s.pc = joined(h, pull());
    }
};
template <class Memory>
Interp(Memory&, CpuState&) -> Interp<Memory>;

}  // namespace sim::hc08
