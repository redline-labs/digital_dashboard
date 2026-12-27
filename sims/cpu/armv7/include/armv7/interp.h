// The domain in which a value is a number (semantics.h): what the interpreter and the block engine run.
//
// An instruction that faults has its exception taken here, and `stop` is what execute_insn is to return.
#pragma once

#include <bit>
#include <cstdint>

#include "armv7/cpu_state.h"
#include "armv7/isa.h"
#include "armv7/semantics.h"
#include "armv7/system.h"

namespace sim::armv7 {

[[gnu::always_inline]] constexpr bool condition_passed(uint32_t cpsr, uint32_t cond) {
    struct Flags {
        uint32_t cpsr;
        constexpr bool minus() const { return (cpsr & kCpsrN) != 0; }
        constexpr bool nought() const { return (cpsr & kCpsrZ) != 0; }
        constexpr bool carry() const { return (cpsr & kCpsrC) != 0; }
        constexpr bool overflow() const { return (cpsr & kCpsrV) != 0; }
        static constexpr bool known(bool f) { return f; }
        static constexpr bool is(bool f, bool what) { return f == what; }
        static constexpr bool same(bool f, bool g) { return f == g; }
        static constexpr bool both(bool f, bool g) { return f && g; }
    };
    return is_always(cond) || semantics::condition(Flags{cpsr}, cond);
}

template <class Env>
struct Interp {
    CpuState& s;  // with the PC already past the instruction
    Env& env;
    uint32_t at;             // the instruction's address
    bool thumb;
    bool in_it;              // it is in an IT block
    uint32_t spsr;           // the CPSR as an exception that it takes saves it
    bool left = false;       // for an exception
    Stop stop{};

    [[gnu::always_inline]] constexpr bool stopped() const { return left; }
    [[gnu::always_inline]] constexpr void leave(Stop how) {
        left = true;
        stop = how;
    }

    // ---------------------------------------------------------------------------------- registers
    [[gnu::always_inline]] constexpr uint32_t pc() const { return at; }
    [[gnu::always_inline]] constexpr uint32_t gpr(unsigned n) const { return s.r[n]; }
    [[gnu::always_inline]] constexpr void set_gpr(unsigned n, uint32_t v) const { s.r[n] = v; }

    // ---------------------------------------------------------------------------------- arithmetic
    static constexpr uint32_t constant(uint32_t v) { return v; }
    static constexpr uint32_t add(uint32_t a, uint32_t b) { return a + b; }
    static constexpr uint32_t subtract(uint32_t a, uint32_t b) { return a - b; }
    static constexpr uint32_t step(uint32_t a, uint32_t by) { return a + by; }
    static constexpr uint32_t multiply(uint32_t a, uint32_t b) { return a * b; }
    [[gnu::always_inline]] static constexpr Sum<uint32_t, bool> add(uint32_t a, uint32_t b, bool carry) {
        const uint64_t sum = uint64_t(a) + b + (carry ? 1 : 0);
        return {uint32_t(sum), (sum >> 32) != 0};
    }
    [[gnu::always_inline]] static constexpr Sum<uint32_t, bool> subtract(uint32_t a, uint32_t b, bool no_borrow) {
        return add(a, ~b, no_borrow);
    }
    static constexpr bool carried(uint32_t a, uint32_t, uint32_t r) { return r < a; }
    static constexpr bool no_borrow(uint32_t a, uint32_t b) { return a >= b; }
    static constexpr bool sum_overflows(uint32_t a, uint32_t b) { return sum_overflows(a, b, a + b); }
    static constexpr bool difference_overflows(uint32_t a, uint32_t b) { return difference_overflows(a, b, a - b); }
    static constexpr bool sum_overflows(uint32_t a, uint32_t b, uint32_t r) { return negative((a ^ r) & (b ^ r)); }
    static constexpr bool difference_overflows(uint32_t a, uint32_t b, uint32_t r) {
        return negative((a ^ b) & (a ^ r));
    }
    static constexpr uint32_t both_bits(uint32_t a, uint32_t b) { return a & b; }
    static constexpr uint32_t either_bit(uint32_t a, uint32_t b) { return a | b; }
    static constexpr uint32_t one_bit(uint32_t a, uint32_t b) { return a ^ b; }
    static constexpr uint32_t complement(uint32_t a) { return ~a; }
    template <unsigned S>
    static constexpr uint32_t extended(uint32_t a) {
        return S == 1 ? uint32_t(int32_t(int8_t(uint8_t(a)))) : uint32_t(int32_t(int16_t(uint16_t(a))));
    }
    static constexpr uint32_t shift_left(uint32_t a, uint32_t n) { return n > 31 ? 0 : a << n; }
    static constexpr uint32_t shift_right(uint32_t a, uint32_t n) { return n > 31 ? 0 : a >> n; }
    static constexpr uint32_t shift_algebraic(uint32_t a, uint32_t n) {
        return uint32_t(int32_t(a) >> (n > 31 ? 31 : n));
    }
    static constexpr uint32_t rotate_right(uint32_t a, uint32_t n) { return std::rotr(a, int(n & 31)); }
    static constexpr uint32_t leading_zeros(uint32_t a) { return uint32_t(std::countl_zero(a)); }
    static constexpr uint32_t bytes_reversed(uint32_t a) { return std::byteswap(a); }
    static constexpr uint32_t bits_reversed(uint32_t a) {
        a = ((a >> 1) & 0x55555555) | ((a & 0x55555555) << 1);
        a = ((a >> 2) & 0x33333333) | ((a & 0x33333333) << 2);
        a = ((a >> 4) & 0x0F0F0F0F) | ((a & 0x0F0F0F0F) << 4);
        return std::byteswap(a);
    }
    static constexpr uint32_t nearest(int64_t v, int64_t least, int64_t most) {
        return uint32_t(v < least ? least : v > most ? most : v);
    }
    template <bool kSigned>
    static constexpr uint32_t saturated(uint32_t a, unsigned bits) {
        const int64_t above = int64_t(1) << (kSigned ? bits - 1 : bits);
        return nearest(int32_t(a), kSigned ? -above : 0, above - 1);
    }
    static constexpr uint32_t saturated_sum(uint32_t a, uint32_t b) {
        return nearest(int64_t(int32_t(a)) + int32_t(b), INT32_MIN, INT32_MAX);
    }
    static constexpr uint32_t saturated_difference(uint32_t a, uint32_t b) {
        return nearest(int64_t(int32_t(a)) - int32_t(b), INT32_MIN, INT32_MAX);
    }
    static constexpr uint32_t select(bool f, uint32_t a, uint32_t b) { return f ? a : b; }

    // ---------------------------------------------------------------------------------- 64 bits
    template <bool kSigned>
    static constexpr uint64_t widened(uint32_t a) {
        return kSigned ? uint64_t(int64_t(int32_t(a))) : uint64_t(a);
    }
    template <bool kSigned>
    static constexpr uint64_t product(uint32_t a, uint32_t b) {
        return widened<kSigned>(a) * widened<kSigned>(b);
    }
    static constexpr uint64_t joined(uint32_t high, uint32_t low) { return uint64_t(high) << 32 | low; }
    static constexpr uint64_t long_sum(uint64_t a, uint64_t b) { return a + b; }
    static constexpr uint64_t long_difference(uint64_t a, uint64_t b) { return a - b; }
    static constexpr uint32_t low(uint64_t l) { return uint32_t(l); }
    static constexpr uint32_t middle(uint64_t l) { return uint32_t(l >> 16); }
    static constexpr uint32_t high(uint64_t l) { return uint32_t(l >> 32); }
    static constexpr bool fits(uint64_t l) { return widened<true>(uint32_t(l)) == l; }

    // ---------------------------------------------------------------------------------- flags
    static constexpr bool known(bool f) { return f; }
    static constexpr bool either(bool f, bool g) { return f || g; }
    static constexpr bool both(bool f, bool g) { return f && g; }
    static constexpr bool is(bool f, bool what) { return f == what; }
    static constexpr bool choose(bool f, bool g, bool h) { return f ? g : h; }
    template <bool kSigned>
    static constexpr bool less(uint32_t a, uint32_t b) { return kSigned ? int32_t(a) < int32_t(b) : a < b; }
    static constexpr bool equal(uint32_t a, uint32_t b) { return a == b; }
    static constexpr bool zero(uint32_t a) { return a == 0; }
    static constexpr bool negative(uint32_t a) { return (a >> 31) != 0; }
    static constexpr bool bit(uint32_t a, unsigned n) { return ((a >> n) & 1) != 0; }

    [[gnu::always_inline]] constexpr bool sets_flags(const Insn& in) const {
        return in.has(flag::kS) || (in.has(flag::kSOutsideIt) && !in_it);
    }
    [[gnu::always_inline]] constexpr void put(uint32_t which, bool f) const {
        s.cpsr = (s.cpsr & ~which) | (f ? which : 0);
    }
    [[gnu::always_inline]] constexpr bool carry() const { return (s.cpsr & kCpsrC) != 0; }
    [[gnu::always_inline]] constexpr void set_carry(bool f) const { put(kCpsrC, f); }
    [[gnu::always_inline]] constexpr void set_overflow(bool f) const { put(kCpsrV, f); }
    [[gnu::always_inline]] constexpr void set_nz(uint32_t r) const {
        s.cpsr = (s.cpsr & ~(kCpsrN | kCpsrZ)) | (r & kCpsrN) | (r == 0 ? kCpsrZ : 0);
    }
    [[gnu::always_inline]] constexpr void set_nz_long(uint64_t l) const {
        s.cpsr = (s.cpsr & ~(kCpsrN | kCpsrZ)) | (high(l) & kCpsrN) | (l == 0 ? kCpsrZ : 0);
    }
    [[gnu::always_inline]] constexpr void note_saturation(bool f) const { s.cpsr |= f ? kCpsrQ : 0; }
    [[gnu::always_inline]] constexpr bool greater_or_equal(unsigned k) const { return bit(s.cpsr, 16 + k); }
    [[gnu::always_inline]] constexpr void set_greater_or_equal(unsigned k, bool f) const { put(0x10000u << k, f); }

    // ---------------------------------------------------------------------------------- memory
    [[gnu::always_inline]] constexpr void abort(Fault f, uint32_t ea, bool write) {
        leave(data_abort(s, env, f, ea, write, at, spsr));
    }
    [[gnu::always_inline]] constexpr void must_align(uint32_t ea, uint32_t bytes, bool write) {
        if ((ea & (bytes - 1)) != 0) [[unlikely]] {
            abort({fs::kAlignment, 0}, ea, write);
        }
    }
    template <unsigned S>
    [[gnu::always_inline]] constexpr void aligned(uint32_t ea, bool write) {
        if ((s.cp15.sctlr & kSctlrA) != 0) {
            must_align(ea, S, write);
        }
    }
    template <unsigned S>
    [[gnu::always_inline]] constexpr uint32_t load(uint32_t ea, bool user) {
        uint32_t v = 0;
        if (const Fault f = env.load(ea, S, &v, user); f) [[unlikely]] {
            abort(f, ea, false);
        }
        return v;
    }
    template <unsigned S>
    [[gnu::always_inline]] constexpr void store(uint32_t ea, uint32_t v, bool user) {
        if (const Fault f = env.store(ea, S, v, user); f) [[unlikely]] {
            abort(f, ea, true);
        }
    }
    [[gnu::always_inline]] constexpr void mark(uint32_t ea, unsigned bytes) {
        if (const Fault f = env.exclusive_mark(ea, bytes); f) [[unlikely]] {
            abort(f, ea, false);
        }
    }
    [[gnu::always_inline]] constexpr bool claim(uint32_t ea, unsigned bytes) {
        bool held = false;
        if (const Fault f = env.exclusive_check(ea, bytes, &held); f) [[unlikely]] {
            abort(f, ea, true);
        } else if (!held) {
            stop = Stop{StopKind::Yield, s.pc, 0};  // let the other core make the progress that this one waits on
        }
        return held;
    }
    [[gnu::always_inline]] static constexpr void when(bool f, const auto& statements) {
        if (f) {
            statements();
        }
    }

    // ---------------------------------------------------------------------------------- control
    [[gnu::always_inline]] constexpr void jump(const Insn&, uint32_t to) const { branch_write_pc(s, to); }
    [[gnu::always_inline]] constexpr void jump_if(bool f, uint32_t to) const {
        if (f) {
            branch_write_pc(s, to);
        }
    }
    [[gnu::always_inline]] constexpr void exchange(const Insn&, uint32_t to) const { bx_write_pc(s, to); }
    [[gnu::always_inline]] constexpr void return_from_exception(const Insn&, uint32_t to) {
        if (!exception_return(s, env, to)) {
            leave(undefined_insn(s, env, at, thumb, spsr));
        }
    }
};

}  // namespace sim::armv7
