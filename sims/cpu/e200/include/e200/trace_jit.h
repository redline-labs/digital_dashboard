// The JIT of x86-64 hosts: hot guest paths translated to host code. (AArch64 has the block translator of e200/jit.h.)
//
// A translation is a TRACE: the path the program has been taking from one address on, followed through branches, calls
// and returns, with a guard at each it assumed, and round a small loop several times. Its whole cost in cycles is
// charged on entry, so a trace runs only if every instruction of it starts before the limit; what is left before the
// limit is interpreted. That is what makes the JIT stop on the same instruction as the interpreter.
//
// Which way a branch goes is learned while the interpreter still runs it, and may change later: the ways out are
// counted, and a trace that is mostly left at one branch is made again, following that branch the other way.
//
// There are two tiers. The long traces run most of the time; where the next one no longer fits, short ones take over,
// so that only the last few instructions before a limit are interpreted.
//
// A trace holds for one Mode: how addresses translate, and what the SPE's inline arithmetic takes for granted. Only a
// few instructions change either; after one, native code returns to the engine, which goes on with that mode's traces.
//
// A trace leaves (src/jit/ir.h) by
//   a link   to where a guard's branch goes, or the trace's end: patched to jump to that address's trace once there is
//            one
//   a bail   just before an instruction that turned out to be the interpreter's (one that faults)
//   an event after an instruction that made an interrupt due, moved the limit, or wrote to code
// and always with the whole guest state back in the CpuState.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "e200/cpu_state.h"
#include "e200/isa.h"
#include "e200/jit.h"

namespace sim::e200 {
class Machine;
}

namespace sim::e200::jit {

inline constexpr bool kHostHasTraces =
#if defined(__x86_64__)
    true;
#else
    false;
#endif

enum class Tier : uint8_t { Long, Short };

// What native code reads and writes besides the CpuState. In the Machine, so that one register reaches both.
struct Native {
    uint64_t entry_limit = 0;  // the cycle count the budget runs out at
    void* link = nullptr;      // the way out it left by, if that can be linked
    uint32_t bailed = 0;
    // The last inline SPE operation: SPEFSCR's status of it is worked out only when native code has returned.
    uint32_t spe = 0;
    uint32_t spe_a = 0;
    uint32_t spe_b = 0;
    uint32_t host_mxcsr = 0;
    uint32_t guest_mxcsr = 0x9FC0;  // denormals are zeros, in and out; every exception masked
};

struct Mode {
    uint32_t translation = 0;  // the TLB and the PID, by a number the engine gives each it has seen
    uint32_t space = 0;        // MSR's PR, IS and DS
    bool inline_spe = false;   // round to nearest, with the sticky inexact flag set already
    bool operator==(const Mode& other) const = default;
};

class TraceEngine {
   public:
    explicit TraceEngine(Machine& machine);
    ~TraceEngine();
    TraceEngine(const TraceEngine&) = delete;
    TraceEngine& operator=(const TraceEngine&) = delete;

    // How often an address is reached by a branch before it is translated.
    // Before any code runs (a count under way is of the old number).
    void set_threshold(uint32_t arrivals, uint32_t review_after) {
        threshold_ = arrivals;
        review_after_ = review_after;
    }
    // Forgets every trace. Not while native code runs.
    void reset();
    // The physical page was written: no trace with code from it is entered again.
    void drop_page(uint32_t page);
    // The TLB, the PID or the MSR's address spaces may have changed.
    void mode_changed() {
        mode_known_ = false;
    }

    // The engine loop (run_core's contract, e200/cpu.h).
    Stop run();

    JitStatistics stats;

   private:
    struct Impl;
    struct Traces;
    struct Translated;
    struct Helpers;
    enum class Entered : uint8_t {
        Yes,
        Bailed,  // yes, and the instruction at pc is now the interpreter's
        No,      // there is no trace yet, or no time for it
        Never,   // nor can there be: the instruction cannot be fetched
    };
    Entered enter(Tier tier, uint32_t pc);
    Translated* find(Tier tier, uint32_t pc);
    Translated* translate(Tier tier, uint32_t pc);
    void link_to(Translated& trace);
    void drop(Translated& trace);
    void review(Translated& trace);
    void select_mode();
    void finish_spe();
    bool must_leave() const;

    Machine& m_;
    uint32_t threshold_ = 40;
    uint32_t review_after_ = 65536;
    bool mode_known_ = false;
    bool dropped_ = false;  // a trace was, since native code was entered
    Stop stop_;             // of an instruction run for native code
    std::vector<uint8_t> bias_;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sim::e200::jit
