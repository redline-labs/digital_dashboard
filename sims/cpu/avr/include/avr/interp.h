// The domain in which a value is a number (semantics.h): what the interpreter runs, and, over a memory that is
// constexpr, what a static_assert does.
//
// Memory has read(address), write(address, value) and write_bit(address, n, on) in the data space.
#pragma once

#include <array>
#include <cstdint>

#include "avr/core.h"
#include "avr/isa.h"
#include "avr/semantics.h"

namespace sim::avr {

using Flash = std::array<uint16_t, kFlashWords>;

constexpr uint8_t flash_byte(const Flash& flash, uint16_t address) {
    const uint16_t w = flash[(address >> 1) & kPcMask];
    return uint8_t((address & 1) ? w >> 8 : w);
}

template <class Memory>
struct Interp {
    using Result = Sum<uint16_t, bool>;

    Memory& m;
    CpuState& s;
    const Flash& flash;

    template <unsigned S>
    static constexpr uint32_t kSign = 1u << (8 * S - 1);
    template <unsigned S>
    static constexpr uint32_t kTop = 2 * kSign<S>;  // (of 1 or 2 bytes)

    // ---------------------------------------------------------------------------------- registers
    constexpr uint16_t reg(unsigned r) const { return s.data[r]; }
    constexpr void set_reg(unsigned r, uint16_t v) const { s.data[r] = uint8_t(v); }
    constexpr uint16_t pair(unsigned r) const { return s.word(r); }
    constexpr void set_pair(unsigned r, uint16_t v) const { s.set_word(r, v); }
    constexpr void copy_pair(unsigned to, unsigned from) const { set_pair(to, pair(from)); }

    // ---------------------------------------------------------------------------------- arithmetic
    template <unsigned S>
    static constexpr uint16_t constant(uint32_t v) {
        return uint16_t(v & (kTop<S> - 1));
    }
    template <unsigned S>
    static constexpr Result result(uint32_t full, uint32_t halves, uint32_t signs) {
        const uint16_t r = constant<S>(full);
        const bool v = (signs & kSign<S>) != 0;
        return {r, full >= kTop<S>, ((halves ^ r) & 0x10) != 0, v, sign<S>(r) != v};
    }
    template <unsigned S>
    static constexpr Result add(uint16_t a, uint16_t b, bool carry = false) {
        const uint32_t sum = uint32_t(a) + b + (carry ? 1 : 0);
        return result<S>(sum, a ^ b, (a ^ sum) & (b ^ sum));
    }
    template <unsigned S>
    static constexpr Result subtract(uint16_t a, uint16_t b, bool borrow = false) {
        const uint32_t difference = uint32_t(a) - b - (borrow ? 1 : 0);
        return result<S>(difference, a ^ b, (uint32_t(a) ^ b) & (a ^ difference));
    }
    static constexpr Result compare(uint16_t a, uint16_t b, bool borrow = false) { return subtract<1>(a, b, borrow); }
    static constexpr uint16_t both_bits(uint16_t a, uint16_t b) { return a & b; }
    static constexpr uint16_t either_bit(uint16_t a, uint16_t b) { return a | b; }
    static constexpr uint16_t one_bit(uint16_t a, uint16_t b) { return a ^ b; }
    static constexpr uint16_t complement(uint16_t a) { return a ^ 0xFF; }
    static constexpr uint16_t swapped(uint16_t a) { return uint8_t((a << 4) | (a >> 4)); }
    static constexpr uint16_t step(uint16_t w, int by) { return uint16_t(w + by); }
    template <Op kOp>
    constexpr uint16_t shifted(uint16_t a) const {
        static_assert(kOp == Op::Asr || kOp == Op::Lsr || kOp == Op::Ror);
        const unsigned top = kOp == Op::Asr ? a & 0x80u : kOp == Op::Ror && c() ? 0x80u : 0u;
        return uint16_t((a >> 1) | top);
    }
    static constexpr uint16_t multiply(bool a_signed, bool b_signed, uint16_t a, uint16_t b) {
        return uint16_t((a_signed ? int8_t(a) : int(a)) * (b_signed ? int8_t(b) : int(b)));
    }
    static constexpr uint16_t doubled(uint16_t w) { return uint16_t(w << 1); }
    constexpr uint16_t with_t(uint16_t a, unsigned n) const {
        return uint16_t((a & ~(1u << n)) | (s.flag(sreg::kT) ? 1u << n : 0));
    }

    // ---------------------------------------------------------------------------------- flags
    static constexpr bool known(bool f) { return f; }
    template <unsigned S>
    static constexpr bool zero(uint16_t v) { return v == 0; }
    template <unsigned S>
    static constexpr bool sign(uint16_t v) { return (v & kSign<S>) != 0; }
    template <unsigned S>
    static constexpr bool bit(uint16_t v, unsigned n) { return ((v >> n) & 1) != 0; }
    static constexpr bool equal(uint16_t a, uint16_t b) { return a == b; }
    constexpr bool still_zero(uint16_t v) const { return v == 0 && s.flag(sreg::kZ); }
    static constexpr bool shift_overflow(uint16_t v, uint16_t a) { return (((v >> 7) ^ a) & 1) != 0; }
    constexpr bool status(unsigned n) const { return bit<1>(s.data[kSreg], n); }
    constexpr bool c() const { return s.flag(sreg::kC); }
    template <uint8_t kMask>
    constexpr void set_flags(const Status<bool>& f) const {
        const auto bits = uint8_t((f.h ? sreg::kH : 0) | (f.s ? sreg::kS : 0) | (f.v ? sreg::kV : 0) |
                                  (f.n ? sreg::kN : 0) | (f.z ? sreg::kZ : 0) | (f.c ? sreg::kC : 0));
        s.data[kSreg] = uint8_t((s.data[kSreg] & ~kMask) | (bits & kMask));
    }
    constexpr void set_t(uint16_t a, unsigned n) const { set_status_bit(6, bit<1>(a, n)); }
    constexpr void set_status(unsigned n, bool on) const {
        if (n == 7 && on && !s.flag(sreg::kI)) {
            s.irq_inhibit = true;
        }
        set_status_bit(n, on);
    }
    constexpr void set_status_bit(unsigned n, bool on) const {
        s.data[kSreg] = uint8_t((s.data[kSreg] & ~(1u << n)) | (on ? 1u << n : 0));
    }

    // ---------------------------------------------------------------------------------- memory
    constexpr uint16_t load(uint16_t p, unsigned k) const { return m.read(uint16_t(p + k)); }
    constexpr void store(uint16_t p, unsigned k, uint16_t v) const { m.write(uint16_t(p + k), uint8_t(v)); }
    constexpr uint16_t load_at(uint16_t address) const { return m.read(address); }
    constexpr void store_at(uint16_t address, uint16_t v) const { m.write(address, uint8_t(v)); }
    constexpr void write_bit(uint16_t address, uint8_t n, bool on) const { m.write_bit(address, n, on); }
    constexpr uint16_t load_flash(uint16_t address) const { return flash_byte(flash, address); }
    constexpr void push(uint16_t v) const {
        const uint16_t sp = s.sp();
        m.write(sp, uint8_t(v));
        s.set_word(kSpl, uint16_t(sp - 1));
    }
    constexpr uint16_t pop() const {
        const auto sp = uint16_t(s.sp() + 1);
        s.set_word(kSpl, sp);
        return m.read(sp);
    }

    // ---------------------------------------------------------------------------------- control: s.pc is past the insn
    constexpr void go(uint32_t to) const { s.pc = to & kPcMask; }
    constexpr void branch(const Insn& in, bool flag, bool when) const {
        if (flag == when) {
            go(s.pc + in.k);
            s.cycles++;
        }
    }
    constexpr void skip(const Insn&, bool flag, bool when) const {
        if (flag == when) {
            const uint32_t words = two_words(flash[s.pc]) ? 2 : 1;
            go(s.pc + words);
            s.cycles += words;
        }
    }
    constexpr void jump(const Insn& in) const { go(target_of(in, s.pc)); }
    constexpr void jump_indirect(uint16_t to) const { go(to); }
    // (inline, as are calls and returns: a function would take `this`, and an engine would then store the three references above
    // before every instruction; 6% of the block engine)
    [[gnu::always_inline]] constexpr void push_pc() const {
        push(uint8_t(s.pc));
        push(uint8_t(s.pc >> 8));
    }
    [[gnu::always_inline]] constexpr void call(const Insn& in) const {
        push_pc();
        jump(in);
    }
    [[gnu::always_inline]] constexpr void call_indirect(uint16_t to) const {
        push_pc();
        go(to);
    }
    [[gnu::always_inline]] constexpr void return_() const {
        const uint16_t high = pop();
        const uint16_t low = pop();
        go((uint32_t(high) << 8) | low);
    }
};
template <class Memory>
Interp(Memory&, CpuState&, const Flash&) -> Interp<Memory>;

}  // namespace sim::avr
