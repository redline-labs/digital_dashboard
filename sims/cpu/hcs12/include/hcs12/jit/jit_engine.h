// The Jit engine: code in flash as x86-64 code, translated the first time it is reached.
//
// The loop is run_core's, a block at a time. A block is entered only when all its cycles fit under the limit, so no
// instruction in it would have met the limit, and nothing in it can raise an interrupt or lower the limit except an
// access that is not to plain memory. Such an instruction is run by the interpreter (a "step"), or, if its address is
// known to be a device's, calls the environment itself; the block goes on after it only if none of that has happened. So
// the steps, stops and bus accesses are the interpreter's.
//
// Every block is there twice. The second, careful copy looks at the limit before each instruction and leaves all flags as
// they are after each. It runs up to a limit that is in the block's middle, and can be entered at any instruction: where
// an interrupt returns to is rarely where a block starts.
//
// The environment is the interpreter's (hcs12/cpu.h) and has memory(), the FlatMemory, and
// irq_lines_at(), the word that irq_pending() finds is not 0.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

#include "common/jit/code_memory.h"
#include "hcs12/block_engine.h"
#include "hcs12/cpu.h"
#include "hcs12/jit/native_abi.h"

namespace sim::hcs12::jit {

bool host_supported();

struct JitStatistics {
    uint64_t blocks = 0;       // translated
    uint64_t code_bytes = 0;
    uint64_t entries = 0;      // from the engine's loop into generated code
    uint64_t steps = 0;        // instructions run by the interpreter in the middle of a block
    uint64_t interpreted = 0;  // and outside one: code in RAM, or right after a CLI
    uint64_t resets = 0;       // everything dropped: flash changed, or the code memory was full
};

class JitCache {
   public:
    explicit JitCache(DecodeCache& decoded, size_t code_bytes = size_t{16} << 20);
    ~JitCache();
    JitCache(const JitCache&) = delete;
    JitCache& operator=(const JitCache&) = delete;

    struct Block {
        const void* body = nullptr;  // where another block jumps to, its cycles taken off the budget already
        uint32_t cycles = 0;
        const void* careful = nullptr;  // where it does if they do not fit, none taken off
    };

    // Whether there is code to go on at `pc` with, translated if need be with what it leads to.
    template <class Env>
    bool has(uint16_t pc, Env& env) {
        if (stale_) {
            reset();
        }
        if (resume_[pc] == leave_) {
            if (!is_in_flash(env.memory(), pc)) {
                return false;
            }
            translate(pc, env.memory(), [&env, this](uint16_t at) -> const Insn& {
                return decoded_.get(at, [&env](uint16_t a) { return env.fetch(a); });
            });
        }
        return resume_[pc] != leave_;
    }

    // Everything goes, at once or when the running code has come back.
    void drop() {
        stale_ = true;
    }
    bool stale() const {
        return stale_;
    }
    void reset();

    void enter(Context& context, uint16_t pc) {
        stats.entries++;
        enter_(&context, resume_[pc]);
    }

    JitStatistics stats;

   private:
    friend class Translator;

    void translate(uint16_t pc, const FlatMemory& memory, const std::function<const Insn&(uint16_t)>& decode);
    void emit_runtime();

    DecodeCache& decoded_;
    sim::jit::CodeMemory memory_;
    std::vector<Block> blocks_;       // by pc
    std::vector<const void*> table_;  // by pc: the block behind a look at the budget, or the way out
    std::vector<const void*> resume_;  // the same, or a careful copy's instruction, or the way out
    std::deque<StepInfo> steps_;
    std::deque<AccessInfo> accesses_;
    bool stale_ = false;

    void (*enter_)(Context*, const void* gate) = nullptr;
    const void* leave_ = nullptr;  // eax: the pc
    const void* step_ = nullptr;   // called, r10: the StepInfo; comes back if the block goes on
    const void* step_and_go_ = nullptr;  // jumped to: goes on at the pc the instruction left
    const void* access_ = nullptr;  // called, rax: the AccessInfo; leaves what was read there, and all else as it was
};

template <class Env>
uint32_t jit_step(Context* c, const StepInfo* info) {
    Env& env = *static_cast<Env*>(c->env);
    CpuState& s = *c->state;
    auto& cache = *static_cast<JitCache*>(c->cache);
    cache.stats.steps++;
    s.pc = info->pc;
    s.cycles = c->limit - uint64_t(c->budget) - info->charged;
    const Stop stop = execute_insn(s, env, info->insn);
    c->limit = env.cycle_limit();
    c->budget = int64_t(c->limit - s.cycles) - int64_t{info->after};
    if (stop.kind != StopKind::None) {
        c->stop = stop;
        return 0;
    }
    // only where run_core would run the next instruction without a check that could go otherwise
    const bool interrupted = env.irq_pending() && !s.flag(ccr::kI);
    return !s.irq_inhibit && !interrupted && !cache.stale() && (info->goes || (s.pc == info->insn.next && c->budget >= 0)) ? 1 : 0;
}

template <class Env>
uint32_t jit_access(Context* c, const AccessInfo* info) {
    Env& env = *static_cast<Env*>(c->env);
    CpuState& s = *c->state;
    FlatMemory& memory = *c->memory;
    s.pc = info->next;
    s.cycles = c->limit - uint64_t(c->budget) - info->after;
    const auto low = uint16_t(info->address + 1);
    uint32_t value = 0;
    if (info->write) {
        value = memory.passed;
        if (info->size == 2) {
            env.write(info->address, uint8_t(value >> 8));
            env.write(low, uint8_t(value));
        } else {
            env.write(info->address, uint8_t(value));
        }
    } else {
        value = env.read(info->address);
        if (info->size == 2) {
            value = value << 8 | env.read(low);
        }
    }
    c->limit = env.cycle_limit();
    c->budget = int64_t(c->limit - s.cycles) - int64_t{info->after};
    const bool interrupted = env.irq_pending() && !s.flag(ccr::kI);
    memory.attention |= uint8_t(interrupted || static_cast<JitCache*>(c->cache)->stale() || c->budget < 0 ? 1 : 0);
    return value;
}

template <class Env>
Stop run_jit(CpuState& s, Env& env, DecodeCache& cache, JitCache& jit) {
    Context context;
    context.state = &s;
    context.memory = &env.memory();
    context.irq_lines = env.irq_lines_at();
    context.env = &env;
    context.cache = &jit;
    context.step = &jit_step<Env>;
    context.access = &jit_access<Env>;

    const auto fetch = [&env](uint16_t addr) { return env.fetch(addr); };
    for (;;) {
        const bool alone = s.irq_inhibit;  // an interrupt may be due right after this instruction
        Stop stop;
        if (before_insn(s, env, stop)) {
            if (stop.kind != StopKind::None) {
                return stop;
            }
            continue;
        }
        if (!alone && jit.has(s.pc, env)) {
            context.limit = env.cycle_limit();
            context.stop = {};
            jit.enter(context, s.pc);
            stop = context.stop;
        } else {
            jit.stats.interpreted++;
            stop = is_in_flash(env.memory(), s.pc) ? execute_insn(s, env, cache.get(s.pc, fetch)) : execute_insn(s, env, decode(s.pc, fetch));
        }
        if (stop.kind != StopKind::None) {
            return stop;
        }
    }
}

}  // namespace sim::hcs12::jit
