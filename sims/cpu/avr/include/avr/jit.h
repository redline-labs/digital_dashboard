// The JIT: hot guest paths translated to host code, entered from the same loop the interpreters run.
//
// A translation is a TRACE: the path the program has been taking from one address on, followed through jumps, calls and
// returns, with a guard at each branch it assumed. Its whole cost in cycles is charged on entry, so a trace runs only
// if every instruction of it starts before the limit; what is left before the limit is interpreted. That is what makes
// the JIT stop on the same instruction as the interpreter.
//
// There are two tiers. The long traces run most of the time; where the next one no longer fits, short ones take over,
// so that only the last few instructions before a limit are interpreted.
//
// A trace leaves (src/jit/ir.h) by
//   a link   to where a guard's branch goes, or the trace's end: patched to jump to that address's trace once there is
//            one
//   a bail   just before an instruction only the interpreter handles: an access outside the SRAM through a pointer,
//            SEI with an interrupt pending. The engine interprets that instruction.
//   an event after a device access that raised an interrupt or moved the limit
// and always with the whole guest state back in Core.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "avr/core.h"
#include "avr/cpu.h"
#include "avr/engines.h"

namespace sim::avr::jit {

enum class Tier : uint8_t { Long, Short };

struct Stats {
    uint64_t traces = 0;
    uint64_t guest_insns = 0;  // in those traces
    uint64_t code_bytes = 0;
    uint64_t entries = 0;      // from the engine loop
    uint64_t bails = 0;
    uint64_t interpreted = 0;  // instructions run outside traces
    uint64_t resets = 0;       // times the code memory filled up
};

class JitEngine {
   public:
    JitEngine(Core& core, DecodeCache& cache);
    ~JitEngine();
    JitEngine(const JitEngine&) = delete;
    JitEngine& operator=(const JitEngine&) = delete;

    // How often an address is reached by a jump before it is translated.
    void set_threshold(uint32_t arrivals) {
        threshold_ = arrivals;
    }
    // Drops every trace: the flash changed.
    void reset();

    const Insn& insn(uint32_t pc) {
        return cache_.get(core_, pc);
    }

    // The engine loop reached `pc` by a transfer of control. Runs native code from there if there is any, or if it is
    // time to make some; false if the interpreter must go on from here.
    bool enter(uint32_t pc) {
        return run(Tier::Long, pc) || run(Tier::Short, pc);
    }
    // The conditional branch or skip at `pc` went one way or the other (the traces follow the usual way).
    void record_branch(uint32_t pc, bool taken) {
        uint8_t& bias = bias_[pc];
        if (taken ? bias < 0xFF : bias > 0) {
            bias = uint8_t(taken ? bias + 1 : bias - 1);
        }
    }

    Stats stats;

   private:
    struct Impl;
    bool translate(Tier tier, uint32_t pc);
    bool run(Tier tier, uint32_t pc);
    void link_to(uint32_t pc);

    Core& core_;
    DecodeCache& cache_;
    uint32_t threshold_ = 40;
    struct Head {
        uint32_t cycles = 0;    // what its trace costs, or 0 while there is none
        uint32_t arrivals = 0;
    };
    std::array<std::array<Head, kFlashWords>, 2> heads_{};
    std::array<uint8_t, kFlashWords> bias_{};  // 0x80 and up: usually taken
    std::unique_ptr<Impl> impl_;
};

constexpr bool conditional(Op op) {
    return op == Op::Brbs || op == Op::Brbc || op == Op::Sbrc || op == Op::Sbrs || op == Op::Sbic || op == Op::Sbis ||
           op == Op::Cpse;
}

// What a helper adds to its result to make native code leave after the instruction.
inline constexpr uint32_t kLeave = 0x100;

inline bool must_leave(const Core& core) {
    return core.irq_ready() || core.limit < core.jit.entry_limit;
}

// The engine loop: avr/cpu.h's run_core, with traces where there are any.
template <class Env>
Stop run_jit(Core& c, Env& env, JitEngine& engine) {
    CpuState& s = c.s;
    c.jit.env = &env;
    // each helper says whether native code must leave: the access ended the quantum, or an interrupt is due
    c.jit.read = [](Core* core, uint32_t address) -> uint32_t {
        const uint8_t value = static_cast<Env*>(core->jit.env)->read(uint16_t(address));
        return value | (must_leave(*core) ? kLeave : 0);
    };
    c.jit.write = [](Core* core, uint32_t address, uint32_t value) -> uint32_t {
        static_cast<Env*>(core->jit.env)->write(uint16_t(address), uint8_t(value));
        return must_leave(*core) ? kLeave : 0;
    };
    c.jit.write_bit = [](Core* core, uint32_t address, uint32_t bit, uint32_t set) -> uint32_t {
        static_cast<Env*>(core->jit.env)->write_bit(uint16_t(address), uint8_t(bit), set != 0);
        return must_leave(*core) ? kLeave : 0;
    };

    bool at_target = true;  // pc was reached by a transfer of control
    for (;;) {
        if (s.cycles >= c.limit) {
            return Stop{StopKind::Limit, uint16_t(s.pc)};
        }
        const bool inhibit = s.irq_inhibit;
        s.irq_inhibit = false;
        s.skip_watch_pc = -1;
        if (c.irq_ready()) {
            if (!inhibit) {
                enter_interrupt(c, env, env.vector_base());
                at_target = true;
                continue;
            }
        } else if (at_target) {
            if (engine.enter(s.pc)) {
                at_target = !c.jit.bailed;
                continue;
            }
        }
        const uint32_t pc = s.pc;
        const Insn& in = engine.insn(pc);
        const Stop stop = execute_insn(c, env, in);
        engine.stats.interpreted++;
        if (stop.kind != StopKind::None) {
            return stop;
        }
        at_target = transfers_control(in.op);
        if (conditional(in.op)) {
            engine.record_branch(pc, s.pc != ((pc + in.words) & kPcMask));
        }
    }
}

}  // namespace sim::avr::jit
