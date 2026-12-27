// From a trace's intermediate form to host code (emit_x86_64.cpp is the only backend).
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "common/jit/code_memory.h"
#include "jit/ir.h"

namespace sim::e200::jit {

// What a helper adds to a value.
inline constexpr uint64_t kLeave = uint64_t(1) << 32;    // go back to the engine after the instruction
inline constexpr uint64_t kRefused = uint64_t(1) << 33;  // nothing was done: the interpreter must do the instruction

// The functions native code calls. `left`: the budget once the instruction has run.
struct HelperTable {
    uint64_t (*load)(Machine*, uint32_t ea, uint32_t size, int32_t left) = nullptr;
    uint64_t (*store)(Machine*, uint32_t ea, uint32_t size, int32_t left, uint32_t value) = nullptr;
    uint64_t (*spe)(Machine*, uint32_t a, uint32_t b, uint32_t op) = nullptr;
    // execute_insn, with the state in memory; or kLeave: it is as it should be, the pc and the cycles too
    uint64_t (*step)(Machine*, const Insn*, uint32_t cost, int32_t left) = nullptr;
};

// Where native code finds things, as distances from the CpuState.
struct Layout {
    int32_t native = 0;
    int32_t external_input = 0;  // a bool: the interrupt controller asks for the core
    std::array<int32_t, 8> soft_tlbs{};  // by Mode::space (soft_tlb_index)
};

// A trace's way out that can jump straight to another trace once there is one.
struct Link {
    uint32_t count = 0;        // times it is still taken before the engine reviews the trace
    uint32_t* jump = nullptr;  // the 32-bit displacement of a jump; 0 goes to the engine
    uint32_t target = 0;
    Tier tier = Tier::Long;     // its own trace's, and so the target's
    void* trace = nullptr;      // the engine's: the one it leaves
    uint32_t branch = kNoBranch;  // (Exit)
    bool taken = false;
    bool linked = false;
};

struct Compiled {
    void* entry = nullptr;
    size_t bytes = 0;
    std::vector<std::unique_ptr<Link>> links;
    std::vector<Insn> interpreted;  // the code points into it
};

// Where a jump to an address only known when it runs looks its trace up, by jump_index: `entry` is good if `pc` is right.
struct JumpEntry {
    uint32_t pc = 1;  // (no pc is odd)
    uint32_t cycles = 0;  // what the trace costs
    void* entry = nullptr;
};
inline constexpr uint32_t kJumpEntries = 1u << 13;
constexpr uint32_t jump_index(uint32_t pc) {
    return (pc >> 2) & (kJumpEntries - 1);
}

// The code every trace shares, made once per code memory.
struct Stubs {
    // enters native code: (state, budget in cycles, where)
    void (*enter)(CpuState* state, int64_t budget, void* where) = nullptr;
    void* leave = nullptr;       // back out of `enter`, with the pc and the rest of the guest's state stored
    void* leave_as_is = nullptr;  // the same with the cycle count stored too
    // the helpers, called with the host's own floating-point state
    void* load = nullptr;
    void* store = nullptr;
    void* spe = nullptr;
    void* step = nullptr;
};

Stubs emit_stubs(sim::jit::CodeMemory& memory, const Layout& layout, const HelperTable& helpers, Machine* machine);

// nullptr if the code memory is full.
std::unique_ptr<Compiled> emit_trace(sim::jit::CodeMemory& memory, const Stubs& stubs, const Layout& layout,
                                     const Mode& mode, Trace trace, Tier tier, const JumpEntry* jumps);

constexpr size_t soft_tlb_index(uint32_t msr) {
    return ((msr & kMsrPr) ? 4u : 0u) | ((msr & kMsrIs) ? 2u : 0u) | ((msr & kMsrDs) ? 1u : 0u);
}

}  // namespace sim::e200::jit
