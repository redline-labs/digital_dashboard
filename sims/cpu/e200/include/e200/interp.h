// The domain in which a value is a number (semantics.h): what the interpreter runs, and, over an environment that is
// constexpr, what a static_assert does.
//
// An instruction that faults or traps has its interrupt taken here, and `stop` is what execute_insn is to return.
#pragma once

#include <array>
#include <bit>
#include <cstdint>

#include "e200/cpu_state.h"
#include "e200/isa.h"
#include "e200/semantics.h"
#include "e200/system.h"

namespace sim::e200 {

template <class Env>
struct Interp {
    Env& env;
    CpuState& s;
    uint32_t at;             // the instruction's address
    uint32_t next = at + 4;  // where it goes on
    bool left = false;       // for an interrupt
    Stop stop{};

    [[gnu::always_inline]] constexpr bool stopped() const { return left; }
    [[gnu::always_inline]] constexpr void leave(Stop how) {
        left = true;
        stop = how;
    }

    // (inline: a function would take `this`, and an engine would then store all of the above before every instruction)

    // ---------------------------------------------------------------------------------- registers
    [[gnu::always_inline]] constexpr uint32_t pc() const { return at; }
    [[gnu::always_inline]] constexpr uint32_t gpr(unsigned n) const { return s.gpr[n]; }
    [[gnu::always_inline]] constexpr uint32_t lr() const { return s.lr; }
    [[gnu::always_inline]] constexpr uint32_t ctr() const { return s.ctr; }
    [[gnu::always_inline]] constexpr void set_gpr(unsigned n, uint32_t v) const { s.gpr[n] = v; }
    [[gnu::always_inline]] constexpr void set_lr(uint32_t v) const { s.lr = v; }
    [[gnu::always_inline]] constexpr void set_ctr(uint32_t v) const { s.ctr = v; }

    // ---------------------------------------------------------------------------------- arithmetic
    static constexpr uint32_t constant(uint32_t v) { return v; }
    static constexpr uint32_t add(uint32_t a, uint32_t b) { return a + b; }
    static constexpr uint32_t subtract(uint32_t a, uint32_t b) { return a - b; }
    static constexpr uint32_t step(uint32_t a, uint32_t by) { return a + by; }
    [[gnu::always_inline]] static constexpr Sum<uint32_t, bool> add(uint32_t a, uint32_t b, bool carry) {
        const uint64_t sum = uint64_t(a) + b + (carry ? 1 : 0);
        return {uint32_t(sum), (sum >> 32) != 0};
    }
    [[gnu::always_inline]] static constexpr Sum<uint32_t, bool> subtract(uint32_t a, uint32_t b, bool no_borrow) {
        return add(a, ~b, no_borrow);
    }
    static constexpr bool carried(uint32_t a, uint32_t, uint32_t r) { return r < a; }
    static constexpr bool no_borrow(uint32_t a, uint32_t b) { return a >= b; }
    static constexpr bool sum_overflows(uint32_t a, uint32_t b, uint32_t r) { return negative((a ^ r) & (b ^ r)); }
    static constexpr bool difference_overflows(uint32_t a, uint32_t b, uint32_t r) {
        return negative((a ^ b) & (a ^ r));
    }
    static constexpr uint32_t multiply(uint32_t a, uint32_t b) { return a * b; }
    static constexpr int64_t product(uint32_t a, uint32_t b) { return int64_t(int32_t(a)) * int32_t(b); }
    template <bool kSigned>
    static constexpr uint32_t multiply_high(uint32_t a, uint32_t b) {
        return uint32_t((kSigned ? uint64_t(product(a, b)) : uint64_t(a) * b) >> 32);
    }
    static constexpr bool product_overflows(uint32_t a, uint32_t b) { return product(a, b) != int32_t(product(a, b)); }
    template <bool kSigned>
    static constexpr bool no_quotient(uint32_t a, uint32_t b) {
        return b == 0 || (kSigned && a == 0x80000000 && b == ~0u);
    }
    // Undefined in Book E where there is no quotient; the e200 saturates.
    template <bool kSigned>
    static constexpr uint32_t divide(uint32_t a, uint32_t b) {
        if (no_quotient<kSigned>(a, b)) {
            return !kSigned ? ~0u : negative(a) && b == 0 ? 0x80000000 : 0x7FFFFFFF;
        }
        return kSigned ? uint32_t(int32_t(a) / int32_t(b)) : a / b;
    }
    static constexpr uint32_t both_bits(uint32_t a, uint32_t b) { return a & b; }
    static constexpr uint32_t either_bit(uint32_t a, uint32_t b) { return a | b; }
    static constexpr uint32_t one_bit(uint32_t a, uint32_t b) { return a ^ b; }
    static constexpr uint32_t complement(uint32_t a) { return ~a; }
    template <unsigned S>
    static constexpr uint32_t extended(uint32_t a) {
        return S == 1 ? uint32_t(int32_t(int8_t(uint8_t(a)))) : uint32_t(int32_t(int16_t(uint16_t(a))));
    }
    static constexpr uint32_t leading_zeros(uint32_t a) { return uint32_t(std::countl_zero(a)); }
    static constexpr uint32_t rotated_and_masked(uint32_t a, uint32_t n, uint32_t mask) {
        return std::rotl(a, int(n & 31)) & mask;
    }
    static constexpr uint32_t shift_left(uint32_t a, uint32_t n) { return n > 31 ? 0 : a << n; }
    static constexpr uint32_t shift_right(uint32_t a, uint32_t n) { return n > 31 ? 0 : a >> n; }
    static constexpr uint32_t shift_algebraic(uint32_t a, uint32_t n) {
        return uint32_t(int32_t(a) >> (n > 31 ? 31 : n));
    }
    // Whether an algebraic shift of a negative number drops a one: then what is left is not the rounded quotient.
    static constexpr bool lost_ones(uint32_t a, uint32_t n) {
        return negative(a) && (n > 31 || (a & ((1u << n) - 1)) != 0);
    }
    static constexpr uint32_t select(bool f, uint32_t a, uint32_t b) { return f ? a : b; }

    // ---------------------------------------------------------------------------------- flags
    static constexpr bool negative(uint32_t v) { return (v >> 31) != 0; }
    static constexpr bool known(bool f) { return f; }
    static constexpr bool either(bool f, bool g) { return f || g; }
    static constexpr bool both(bool f, bool g) { return f && g; }
    static constexpr bool differ(bool f, bool g) { return f != g; }
    static constexpr bool is(bool f, bool what) { return f == what; }
    template <bool kSigned>
    static constexpr bool less(uint32_t a, uint32_t b) { return kSigned ? int32_t(a) < int32_t(b) : a < b; }
    static constexpr bool equal(uint32_t a, uint32_t b) { return a == b; }
    static constexpr bool zero(uint32_t a) { return a == 0; }
    [[gnu::always_inline]] constexpr bool carry() const { return (s.xer & kXerCa) != 0; }
    [[gnu::always_inline]] constexpr void set_carry(bool f) const { s.xer = f ? s.xer | kXerCa : s.xer & ~kXerCa; }
    [[gnu::always_inline]] constexpr void set_overflow(bool f) const {
        s.xer = f ? s.xer | kXerOv | kXerSo : s.xer & ~kXerOv;
    }

    // ---------------------------------------------------------------------------------- CR
    [[gnu::always_inline]] constexpr uint32_t summary() const { return (s.xer & kXerSo) != 0 ? 1u : 0u; }
    [[gnu::always_inline]] constexpr uint32_t field(unsigned k) const { return s.cr_field(k); }
    [[gnu::always_inline]] constexpr void set_field(unsigned k, uint32_t f) const { s.set_cr_field(k, f); }
    [[gnu::always_inline]] constexpr bool cr_bit(unsigned n) const { return s.cr_bit(n); }
    [[gnu::always_inline]] constexpr void set_cr_bit(unsigned n, bool f) const { s.set_cr_bit(n, f); }
    template <bool kSigned>
    [[gnu::always_inline]] constexpr uint32_t compare(uint32_t a, uint32_t b) const {
        return (less<kSigned>(a, b) ? 8u : a == b ? 2u : 4u) | summary();
    }
    [[gnu::always_inline]] constexpr uint32_t only_equal(bool f) const { return (f ? 2u : 0u) | summary(); }
    [[gnu::always_inline]] constexpr uint32_t status_field() const { return s.xer >> 28; }
    [[gnu::always_inline]] constexpr void clear_status() const { s.xer &= 0x0FFFFFFF; }
    [[gnu::always_inline]] constexpr uint32_t condition() const { return s.cr; }
    [[gnu::always_inline]] constexpr void set_condition(uint32_t fields, uint32_t v) const {
        for (unsigned k = 0; k < 8; ++k) {
            if ((fields & (0x80u >> k)) != 0) {
                s.set_cr_field(k, v >> (28 - 4 * k));
            }
        }
    }

    // ---------------------------------------------------------------------------------- memory
    [[gnu::always_inline]] constexpr void whole(uint32_t ea, uint32_t, bool write, uint32_t alignment) {
        if ((ea & (alignment - 1)) != 0) {
            s.dear = ea;
            s.esr = write ? kEsrSt : 0;
            leave(enter_interrupt(s, env, Vector::Alignment, at));
        }
    }
    template <unsigned S>
    [[gnu::always_inline]] constexpr uint32_t load(uint32_t ea) {
        uint32_t v = 0;
        if (const Fault f = env.load(ea, S, &v); f != Fault::None) [[unlikely]] {
            leave(data_fault(s, env, f, at, ea, false));
        }
        return v;
    }
    template <unsigned S>
    [[gnu::always_inline]] constexpr void store(uint32_t ea, uint32_t v) {
        if (const Fault f = env.store(ea, S, v); f != Fault::None) [[unlikely]] {
            leave(data_fault(s, env, f, at, ea, true));
        }
    }
    [[gnu::always_inline]] constexpr uint32_t load_algebraic(uint32_t ea) { return extended<2>(load<2>(ea)); }
    template <unsigned S>
    static constexpr uint32_t reversed(uint32_t v) {
        return std::byteswap(v) >> (32 - 8 * S);
    }
    template <unsigned S>
    [[gnu::always_inline]] constexpr uint32_t load_reversed(uint32_t ea) {
        return reversed<S>(load<S>(ea));
    }
    template <unsigned S>
    [[gnu::always_inline]] constexpr void store_reversed(uint32_t ea, uint32_t v) {
        store<S>(ea, reversed<S>(v));
    }
    [[gnu::always_inline]] constexpr void clear_line(uint32_t ea) {
        for (uint32_t k = 0; k < 32 && !left; k += 4) {
            store<4>(ea + k, 0);
        }
    }
    [[gnu::always_inline]] constexpr void reserve(uint32_t ea) const {
        s.reserved = true;
        s.reservation = ea;
    }
    [[gnu::always_inline]] constexpr bool store_conditional(uint32_t ea, uint32_t v) {
        const bool holds = s.reserved && s.reservation == ea;
        if (holds) {
            store<4>(ea, v);
        }
        if (!left) {
            s.reserved = false;
        }
        return holds;
    }
    [[gnu::always_inline]] constexpr void spend(uint32_t cycles) const { s.cycles += cycles; }

    // ---------------------------------------------------------------------------------- control
    [[gnu::always_inline]] constexpr void branch(const Insn&, uint32_t to, bool f) {
        if (f) {
            next = to & ~3u;
        }
    }
    [[gnu::always_inline]] constexpr void trap_if(bool f) {
        if (f) {
            leave(program_interrupt(s, env, at, kEsrPtr));
        }
    }
    // Whether the instruction is not for a user's program, which has stopped it then.
    [[gnu::always_inline]] constexpr bool privileged() {
        if ((s.msr & kMsrPr) != 0) [[unlikely]] {
            leave(program_interrupt(s, env, at, kEsrPpr));
        }
        return left;
    }
    [[gnu::always_inline]] constexpr uint32_t special(uint16_t n) {
        uint32_t v = 0;
        if (!(spr_privileged(n) && privileged()) && !read_spr(s, n, &v)) {
            leave(program_interrupt(s, env, at, kEsrPil));
        }
        return v;
    }
    [[gnu::always_inline]] constexpr void set_special(uint16_t n, uint32_t v) {
        if (!(spr_privileged(n) && privileged()) && !write_spr(s, env, n, v)) {
            leave(program_interrupt(s, env, at, kEsrPil));
        }
    }
    [[gnu::always_inline]] constexpr uint32_t msr() { return privileged() ? 0 : s.msr; }
    [[gnu::always_inline]] constexpr void enable_interrupts(uint32_t v) {
        if (!privileged()) {
            s.msr = (s.msr & ~kMsrEe) | (v & kMsrEe);
        }
    }

    // ---------------------------------------------------------------------------------- the SPE
    template <Spe kOp>
    [[gnu::always_inline]] constexpr uint32_t floating(uint32_t a, uint32_t b) const {
        return kSpeFunctions[size_t(kOp)](a, b, &s.spefscr);
    }
    template <Spe kOp>
    [[gnu::always_inline]] constexpr uint32_t relation(uint32_t a, uint32_t b) const {
        return floating<kOp>(a, b) != 0 ? 4 : 0;
    }
    static constexpr uint32_t sign_cleared(uint32_t a) { return a & 0x7FFFFFFF; }
    static constexpr uint32_t sign_set(uint32_t a) { return a | 0x80000000; }
    static constexpr uint32_t sign_changed(uint32_t a) { return a ^ 0x80000000; }
};
template <class Env>
Interp(Env&, CpuState&, uint32_t) -> Interp<Env>;

}  // namespace sim::e200
