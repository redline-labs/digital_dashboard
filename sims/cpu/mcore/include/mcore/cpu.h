// The M·CORE: every instruction run (execute_insn), and the interpreter's loop. What an instruction does to values is
// in mcore/semantics.h; exceptions are the machine's, which is the environment.
//
// The environment is a template parameter, so memory accesses inline and the loop has no virtual calls. It must provide
// (duck-typed; `pc` is always the instruction's):
//
//   const Insn* fetch(uint32_t pc)                     decoded, or nullptr: nothing to fetch there
//   uint16_t    word(uint32_t pc)                      as it is in memory, for a report
//   uint32_t    read(uint32_t ea, unsigned size, uint32_t pc)                  1, 2 or 4 bytes, big-endian
//   uint32_t    read_lit(uint32_t address, uint32_t pc)                        a literal of lrw, jmpi or jsri
//   void        write(uint32_t ea, unsigned size, uint32_t value, uint32_t pc)
//   void        register_list(bool)                    the accesses of an ldm, stm, ldq or stq begin, and have ended
//   Stop        pending                                set by any of these, it ends the run...
//   bool        pending_completes() const              ... after the instruction; or the access has not happened, and
//                                                      the instruction does not
//   uint32_t    insn_cost(const CpuState&, const Insn&, uint32_t pc)           its cycles, from what it is about to use
//   bool        on_trap(CpuState&, uint32_t n, uint32_t& pc)                   each leaves the pc to go on at; false:
//   bool        on_rte(CpuState&, bool fast, uint32_t& pc)                     it has a stop pending
//   bool        on_special(CpuState&, Op, uint32_t& pc)                        bkpt, stop, wait, doze
//   void        on_privilege(CpuState&, uint32_t& pc)  an instruction that is not for a user's program
//   void        on_mtcr(CpuState&, uint32_t n, uint32_t value, uint32_t pc)    has been written
//   void        on_psr(CpuState&, bool set, uint32_t flags, uint32_t pc)       psrset, psrclr: the enables are its
//   void        on_idly4(uint32_t pc)
//
// and for an observed run
//
//   bool        before(uint32_t pc)                    false: it has a stop pending, and the instruction does not run
//   void        branched(uint32_t pc, bool taken)      bt, bf
//   void        jumped(uint32_t pc, Op, uint32_t to)   a jump or a call
//
// Cycles are counted from the front: an instruction's first is counted before it runs, and so is that of the one that a
// limit stops before, which whoever goes on from there has to take back.
#pragma once

#include <cstdint>

#include "mcore/cpu_state.h"
#include "mcore/interp.h"
#include "mcore/isa.h"
#include "mcore/semantics.h"

namespace sim::mcore {

[[gnu::always_inline]] constexpr Stop stop_at(CpuState& s, uint32_t pc, StopKind kind, uint16_t word = 0,
                                              uint32_t value = 0) {
    s.pc = pc;
    return {.kind = kind, .word = word, .pc = pc, .value = value};
}

// One instruction at `pc`, which is moved on. Its first cycle has been counted.
template <bool kObserved, class Env>
[[gnu::always_inline]] constexpr Flow execute_insn(CpuState& s, Env& env, const Insn& in, uint32_t& pc, Stop& stop) {
    // As the environment left it, if it did.
    const auto ended = [&] [[gnu::always_inline]] (uint32_t at) {
        if (env.pending.kind == StopKind::None) [[likely]] {
            return false;
        }
        stop = env.pending;
        if (stop.pc == 0) {
            stop.pc = at;
        }
        s.pc = at;
        return true;
    };
    if constexpr (kObserved) {
        if (!env.before(pc)) [[unlikely]] {
            ended(pc);
            return Flow::Stopped;
        }
    }
    s.cycles += uint64_t{env.insn_cost(s, in, pc)} - 1;  // (a branch that is folded takes none)

    Interp<kObserved, Env> d{env, s, pc};
    if (perform(d, in)) [[likely]] {
        if (d.stop.kind != StopKind::None) [[unlikely]] {
            stop = stop_at(s, pc, d.stop.kind);
            return Flow::Stopped;
        }
        const bool taken_away = d.left && d.flow == Flow::Jumped;  // by an exception
        if (d.asked && ended(taken_away ? d.next : pc)) [[unlikely]] {
            return Flow::Stopped;
        }
        pc = d.next;
        return d.flow;
    }

    // What the environment does, and where it goes on.
    const auto handed_over = [&] [[gnu::always_inline]] (const auto& what) {
        uint32_t next = pc;  // (a copy, as in Interp::privileged)
        const bool goes_on = what(next);
        pc = next;
        return !goes_on && ended(pc) ? Flow::Stopped : Flow::Jumped;
    };
    if (in.op == Op::Trap) {
        return handed_over([&](uint32_t& next) { return env.on_trap(s, in.imm, next); });
    }
    if (in.op == Op::Bkpt) {
        return handed_over([&](uint32_t& next) { return env.on_special(s, in.op, next); });
    }
    if (in.op == Op::Rte || in.op == Op::Rfi || in.op == Op::Stop || in.op == Op::Wait || in.op == Op::Doze) {
        d.privileged();
        if (d.stopped()) {
            pc = d.next;
            return ended(pc) ? Flow::Stopped : Flow::Jumped;
        }
        if (in.op == Op::Rte || in.op == Op::Rfi) {
            return handed_over([&](uint32_t& next) { return env.on_rte(s, in.op == Op::Rfi, next); });
        }
        return handed_over([&](uint32_t& next) { return env.on_special(s, in.op, next); });
    }
    stop = stop_at(s, pc, StopKind::Unsupported, env.word(pc));
    return Flow::Stopped;
}

template <bool kObserved, class Env>
[[gnu::always_inline]] constexpr Flow fetch_and_execute(CpuState& s, Env& env, uint32_t& pc, Stop& stop) {
    const Insn* const fetched = env.fetch(pc);
    if (fetched == nullptr) [[unlikely]] {
        stop = stop_at(s, pc, StopKind::Fetch, 0, pc);
        return Flow::Stopped;
    }
    const Insn in = *fetched;  // a copy: what it does may drop the environment's
    return execute_insn<kObserved>(s, env, in, pc, stop);
}

// Runs from `pc` until something ends it, or until the cycles pass `limit`.
template <bool kObserved, class Env>
constexpr Stop interpret(CpuState& s, Env& env, uint32_t pc, uint64_t limit) {
    Stop stop;
    for (;;) {
        if (++s.cycles > limit) [[unlikely]] {
            return stop_at(s, pc, StopKind::Limit);
        }
        if (fetch_and_execute<kObserved>(s, env, pc, stop) == Flow::Stopped) {
            return stop;
        }
    }
}

// One instruction, whatever it takes: with a limit in cycles, one that takes none would let a second one through. It
// returns as interpret() would before the next.
template <bool kObserved, class Env>
constexpr Stop interpret_one(CpuState& s, Env& env, uint32_t pc) {
    Stop stop;
    ++s.cycles;
    if (fetch_and_execute<kObserved>(s, env, pc, stop) == Flow::Stopped) {
        return stop;
    }
    ++s.cycles;
    return stop_at(s, pc, StopKind::Limit);
}

}  // namespace sim::mcore
