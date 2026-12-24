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
// A trace holds for one Context: the registers that say what a 16-bit address means. Nothing translated changes them,
// so they are compared once, on entry.
//
// A trace leaves (src/jit/ir.h) by
//   a link   to where a guard's branch goes, or the trace's end: patched to jump to that address's trace once there is
//            one
//   a bail   just before an instruction whose operands turned out to be the interpreter's: a pointer to a peripheral,
//            the stack at its limit. The engine interprets that instruction.
//   an event after a device access that made an interrupt due or moved the limit
// and always with the whole guest state back in Core.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "c166/core.h"

namespace sim::c166 {
class Machine;
}

namespace sim::c166::jit {

enum class Tier : uint8_t { Long, Short };

// What a trace was specialised on.
struct Context {
    std::array<uint16_t, 4> dpp{};
    uint16_t cp = 0;
    uint16_t spseg = 0;
    uint16_t stkov = 0;
    uint16_t stkun = 0;
    bool global_bank = false;  // the active register bank is the one in memory, at CP
    bool operator==(const Context&) const = default;

    static Context of(const CpuState& s) {
        return {.dpp = s.dpp, .cp = s.cp, .spseg = s.spseg, .stkov = s.stkov, .stkun = s.stkun, .global_bank = s.bank() < 2};
    }
};

struct Stats {
    uint64_t traces = 0;
    uint64_t guest_insns = 0;  // in those traces
    uint64_t code_bytes = 0;
    uint64_t entries = 0;      // from the engine loop
    uint64_t bails = 0;
    uint64_t interpreted = 0;  // instructions run outside traces
    uint64_t contexts = 0;     // sets of traces
    uint64_t resets = 0;       // times the code memory filled up, or there were too many contexts
};

class JitEngine {
   public:
    JitEngine(Core& core, Machine& machine);
    ~JitEngine();
    JitEngine(const JitEngine&) = delete;
    JitEngine& operator=(const JitEngine&) = delete;

    // How often an address is reached by a jump before it is translated.
    void set_threshold(uint32_t arrivals) {
        threshold_ = arrivals;
    }
    // Drops every trace: the flash changed.
    void reset();

    // The engine loop (c166/cpu.h's contract).
    Stop run();

    Stats stats;

   private:
    struct Impl;
    struct Traces;
    bool translate(Tier tier, uint32_t pc);
    enum class Entered : uint8_t {
        Yes,
        Bailed,  // yes, and the instruction at pc is now the interpreter's
        No,      // there is no trace yet, or no time for it
        Never,
    };
    Entered enter(Tier tier, uint32_t pc);
    void link_to(uint32_t pc);
    void select_context();

    Core& core_;
    Machine& machine_;
    uint32_t threshold_ = 40;
    std::vector<uint8_t> bias_;  // by code word; 0x80 and up: usually taken
    std::unique_ptr<Impl> impl_;
};

}  // namespace sim::c166::jit
