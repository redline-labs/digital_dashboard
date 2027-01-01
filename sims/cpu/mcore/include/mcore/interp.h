// The domain in which a value is a number (semantics.h): what the interpreter runs, and, over an environment that is
// constexpr, what a static_assert does.
//
// What the instruction leads to is left in `next`, `flow` and `stop`. What the environment has to say about an access
// or a control register it says in its `pending` (cpu.h).
#pragma once

#include <array>
#include <bit>
#include <cstdint>

#include "mcore/cpu_state.h"
#include "mcore/isa.h"
#include "mcore/semantics.h"

namespace sim::mcore {

// How the run goes on after an instruction.
enum class Flow : uint8_t {
    Next,             // at the following word
    NextAfterAccess,  // the same, and the access may have reached a device or written code
    Jumped,           // somewhere else: a branch, a call, an exception
    Stopped,          // not at all
};

// A stop the environment has pending that does not let the instruction complete. One that does ends the run after it: a
// load still has its register written.
template <class Env>
[[gnu::always_inline]] constexpr bool refused(const Env& env) {
    return env.pending.kind != StopKind::None && !env.pending_completes();
}

template <bool kObserved, class Env>
struct Interp {
    Env& env;
    CpuState& s;
    uint32_t at;              // the instruction's address
    uint32_t next = at + kInstructionSize;
    Flow flow = Flow::Next;
    bool left = false;        // without having completed
    bool asked = false;       // the environment, which may have a stop pending now
    Stop stop{};

    // (inline: a function would take `this`, and an engine would then store all of the above before every instruction)
    [[gnu::always_inline]] constexpr bool stopped() const { return left; }

    // ---------------------------------------------------------------------------------- registers
    [[gnu::always_inline]] constexpr uint32_t pc() const { return at; }
    [[gnu::always_inline]] constexpr uint32_t gpr(unsigned n) const { return s.r[n]; }
    [[gnu::always_inline]] constexpr void set_gpr(unsigned n, uint32_t v) const { s.r[n] = v; }
    [[gnu::always_inline]] constexpr bool condition() const { return s.c != 0; }
    [[gnu::always_inline]] constexpr void set_condition(bool f) const { s.c = f ? 1 : 0; }

    // ---------------------------------------------------------------------------------- arithmetic
    static constexpr uint32_t constant(uint32_t v) { return v; }
    static constexpr uint32_t add(uint32_t a, uint32_t b) { return a + b; }
    static constexpr uint32_t subtract(uint32_t a, uint32_t b) { return a - b; }
    [[gnu::always_inline]] static constexpr Sum<uint32_t, bool> add(uint32_t a, uint32_t b, bool carry) {
        const uint64_t sum = uint64_t{a} + b + (carry ? 1 : 0);
        return {uint32_t(sum), (sum >> 32) != 0};
    }
    [[gnu::always_inline]] static constexpr Sum<uint32_t, bool> subtract(uint32_t a, uint32_t b, bool no_borrow) {
        return add(a, ~b, no_borrow);
    }
    static constexpr uint32_t multiply(uint32_t a, uint32_t b) { return a * b; }
    template <bool kSigned>
    static constexpr uint32_t divide(uint32_t a, uint32_t b) {
        if (!kSigned) {
            return a / b;
        }
        return b == ~0u ? 0 - a : uint32_t(int32_t(a) / int32_t(b));
    }
    static constexpr uint32_t both_bits(uint32_t a, uint32_t b) { return a & b; }
    static constexpr uint32_t either_bit(uint32_t a, uint32_t b) { return a | b; }
    static constexpr uint32_t one_bit(uint32_t a, uint32_t b) { return a ^ b; }
    static constexpr uint32_t complement(uint32_t a) { return ~a; }
    template <unsigned S>
    static constexpr uint32_t low(uint32_t a) {
        return S == 1 ? uint8_t(a) : uint16_t(a);
    }
    template <unsigned S>
    static constexpr uint32_t extended(uint32_t a) {
        return S == 1 ? uint32_t(int32_t(int8_t(uint8_t(a)))) : uint32_t(int32_t(int16_t(uint16_t(a))));
    }
    static constexpr uint32_t leading_zeros(uint32_t a) { return uint32_t(std::countl_zero(a)); }
    static constexpr uint32_t reversed_bits(uint32_t a) {
        a = ((a >> 1) & 0x55555555) | ((a & 0x55555555) << 1);
        a = ((a >> 2) & 0x33333333) | ((a & 0x33333333) << 2);
        a = ((a >> 4) & 0x0F0F0F0F) | ((a & 0x0F0F0F0F) << 4);
        return std::byteswap(a);
    }
    static constexpr uint32_t shift_left(uint32_t a, uint32_t n) { return n > 31 ? 0 : a << n; }
    static constexpr uint32_t shift_right(uint32_t a, uint32_t n) { return n > 31 ? 0 : a >> n; }
    static constexpr uint32_t shift_algebraic(uint32_t a, uint32_t n) {
        return uint32_t(int32_t(a) >> (n > 31 ? 31 : n));
    }
    static constexpr uint32_t rotated(uint32_t a, unsigned n) { return std::rotl(a, int(n)); }
    static constexpr uint32_t select(bool f, uint32_t a, uint32_t b) { return f ? a : b; }
    static constexpr uint32_t number(bool f) { return f ? 1 : 0; }

    // ---------------------------------------------------------------------------------- flags
    static constexpr bool is(bool f, bool what) { return f == what; }
    static constexpr bool both(bool f, bool g) { return f && g; }
    template <bool kSigned>
    static constexpr bool less(uint32_t a, uint32_t b) { return kSigned ? int32_t(a) < int32_t(b) : a < b; }
    static constexpr bool equal(uint32_t a, uint32_t b) { return a == b; }
    static constexpr bool zero(uint32_t a) { return a == 0; }
    static constexpr bool bit(uint32_t a, unsigned n) { return ((a >> n) & 1) != 0; }

    // ---------------------------------------------------------------------------------- memory
    [[gnu::always_inline]] constexpr void accessed() {
        flow = Flow::NextAfterAccess;
        asked = true;
        left = refused(env);
    }
    template <unsigned S>
    [[gnu::always_inline]] constexpr uint32_t load(uint32_t ea) {
        const uint32_t v = env.read(ea, S, at);
        accessed();
        return v;
    }
    template <unsigned S>
    [[gnu::always_inline]] constexpr void store(uint32_t ea, uint32_t v) {
        if constexpr (S == 4) {
            env.write(ea, S, v, at);
        } else {
            env.write(ea, S, low<S>(v), at);
        }
        accessed();
    }
    [[gnu::always_inline]] constexpr uint32_t literal(uint32_t address) {
        const uint32_t v = env.read_lit(address, at);
        accessed();
        return v;
    }
    struct List {
        Env& env;
        [[gnu::always_inline]] constexpr explicit List(Env& e) : env(e) { env.register_list(true); }
        [[gnu::always_inline]] constexpr ~List() { env.register_list(false); }
        List(const List&) = delete;
        List& operator=(const List&) = delete;
    };
    [[gnu::always_inline]] constexpr List list(bool) const { return List(env); }

    // ---------------------------------------------------------------------------------- control
    [[gnu::always_inline]] constexpr void divide_by_zero_if(bool f) {
        if (f) {
            stop.kind = StopKind::DivideByZero;
            left = true;
        }
    }
    static constexpr uint32_t code_address(uint32_t v) { return v & ~1u; }
    [[gnu::always_inline]] constexpr void go(uint32_t to) {
        next = to;
        flow = Flow::Jumped;
    }
    [[gnu::always_inline]] constexpr void branch(const Insn&, uint32_t to, bool f) {
        if constexpr (kObserved) {
            env.branched(at, f);
        }
        if (f) {
            go(to);
        }
    }
    [[gnu::always_inline]] constexpr void jump(const Insn& in, uint32_t to) {
        if (in.op == Op::Br && to == at) {
            stop.kind = StopKind::Halt;
            left = true;
            return;
        }
        if constexpr (kObserved) {
            env.jumped(at, in.op, to);
        }
        go(to);
    }
    [[gnu::always_inline]] constexpr void call(const Insn& in, uint32_t to) {
        if constexpr (kObserved) {
            env.jumped(at, in.op, to);
        }
        go(to);
    }
    // A copy of the pc goes to the environment: `next` itself never has its address taken, and stays in a register.
    [[gnu::always_inline]] constexpr void privileged() {
        if ((s.psr & psr::kS) == 0) [[unlikely]] {
            uint32_t handler = at;
            env.on_privilege(s, handler);
            go(handler);
            asked = true;
            left = true;
        }
    }
    [[gnu::always_inline]] constexpr uint32_t control_register(unsigned n) const {
        return n == control::kPsr ? s.read_psr() : s.cr[n];
    }
    [[gnu::always_inline]] constexpr void set_control_register(unsigned n, uint32_t v) {
        if (n == control::kPsr) {
            v &= psr::kWritable;
            s.cr[n] = v;
            s.write_psr(v);
        } else if (n == control::kVbr) {
            s.cr[n] = v & control::kVbrWritable;
        } else if (n != control::kGsr) {  // the chip's status: reads only (measured)
            s.cr[n] = v;
        }
        env.on_mtcr(s, n, v, at);
        asked = true;
    }
    // Flags 0 is the register file; the enables are the environment's, which has to look at its interrupts.
    [[gnu::always_inline]] constexpr void change_flags(bool set, uint32_t flags) {
        if (flags == 0) {
            s.select_file(set);
        }
        env.on_psr(s, set, flags, at);
        asked = true;
    }
    [[gnu::always_inline]] constexpr void hold_interrupts() {
        env.on_idly4(at);
        asked = true;
    }
};

}  // namespace sim::mcore
