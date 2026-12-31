// Records what the program does (common/profile.h) while a machine has it: Machine::record(). The machine then runs its
// instructions one at a time, whatever its engine, with the same results; the JIT's code has nowhere to look from.
//
// Not recorded: what is on the stack, whose addresses mean something else at every call, an interrupt's entry, and
// instruction fetches.
#pragma once

#include <algorithm>
#include <cstdint>

#include "common/recorder.h"
#include "hcs12/block_engine.h"
#include "hcs12/cpu.h"
#include "hcs12/isa.h"

namespace sim::hcs12 {

class Recorder final : public common::Recorder {
   public:
    // The stack is from SP up to `stack_top`.
    explicit Recorder(uint16_t stack_top) : common::Recorder(0, 0x10000, 0), stack_top_(stack_top) {}

    // `in`, at `pc`, ran, and `next` is what comes after it; `after_call`: there is a call before that.
    void executed(uint16_t pc, const Insn& in, uint16_t next, bool after_call);
    // The instruction at `pc` accesses `size` bytes with SP at `sp`, or it was there before.
    void accessed(uint16_t pc, uint16_t sp, uint16_t address, uint8_t size, bool write) {
        if (address < sp || address >= stack_top_) {
            used(pc, address, size, write);
        }
    }

   private:
    uint16_t stack_top_;
};

namespace recorder_detail {

// The engines' environment (cpu.h) with somebody looking on, for one instruction.
template <class Env>
struct Recorded {
    Env& env;
    Recorder& recorder;
    const CpuState& s;
    const uint16_t pc = s.pc;
    const uint16_t sp = s.sp;

    void accessed(uint16_t address, unsigned size, bool write) {
        recorder.accessed(pc, std::min(sp, s.sp), address, uint8_t(size), write);
    }
    uint8_t read(uint16_t a) { return env.read(a); }
    void write(uint16_t a, uint8_t v) { env.write(a, v); }
    uint8_t* ram(uint16_t at, unsigned size) { return env.ram(at, size); }
    uint16_t vector_base() const { return env.vector_base(); }
    uint8_t page() const { return env.page(); }
    void set_page(uint8_t p) { env.set_page(p); }
    void background(uint16_t at) { env.background(at); }
};

}  // namespace recorder_detail

// As the block engine, telling `recorder` of everything.
template <class Env>
inline Stop run_recorded(CpuState& s, Env& env, DecodeCache& cache, Recorder& recorder) {
    const auto fetch = [&env](uint16_t addr) { return env.fetch(addr); };
    for (;;) {
        Stop stop;
        if (before_insn(s, env, stop)) {
            if (stop.kind != StopKind::None) {
                return stop;
            }
            continue;
        }
        const uint16_t pc = s.pc;
        const Insn in = is_in_flash(env.memory(), pc) ? cache.get(pc, fetch) : decode(pc, fetch);
        recorder_detail::Recorded<Env> recorded{env, recorder, s};
        stop = execute_insn(s, recorded, in);
        const bool can_return = in.op == Op::Rts || in.op == Op::Jmp;
        recorder.executed(pc, in, s.pc, can_return && is_after_call(s.pc, fetch));
        if (stop.kind != StopKind::None) {
            return stop;
        }
    }
}

}  // namespace sim::hcs12
