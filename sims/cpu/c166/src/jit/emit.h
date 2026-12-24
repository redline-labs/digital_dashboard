// From a trace's intermediate form to host code (emit_x86_64.cpp is the only backend).
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "c166/core.h"
#include "c166/jit.h"
#include "common/jit/code_memory.h"
#include "jit/ir.h"

namespace sim::c166::jit {

// What the helpers of Core::Jit add to a value.
inline constexpr uint32_t kLeave = 0x1'0000;    // go back to the engine after the instruction
inline constexpr uint32_t kRefused = 0x2'0000;  // nothing was accessed: the interpreter must do the instruction
// ... and what marks an address given to them as a 16-bit one, for the page pointers
inline constexpr uint32_t kNearAddress = 0x8000'0000;

// A trace's way out that can jump straight to another trace once there is one.
struct Link {
    uint32_t* jump = nullptr;  // the 32-bit displacement of a jump; initially 0, which goes to the engine
    uint32_t target = 0;
    Tier tier = Tier::Long;      // its own trace's, and so the target's
    const void* set = nullptr;   // the set of traces (one context's) it belongs to
};

struct Compiled {
    void* entry = nullptr;
    size_t bytes = 0;
    std::vector<std::unique_ptr<Link>> links;
};

// The code every trace shares, made once per code memory.
struct Stubs {
    // enters native code: (core, budget in cycles, where)
    void (*enter)(Core* core, int64_t budget, void* where) = nullptr;
    void* leave = nullptr;     // back out of `enter`, with core->s.pc and the rest of the guest state stored
    void* no_trace = nullptr;  // the same with the pc in eax: where addresses without a trace lead
};

Stubs emit_stubs(sim::jit::CodeMemory& memory);

// `entries`: by code word, where the traces of this one's context and tier start. nullptr if the code memory is full.
std::unique_ptr<Compiled> emit_trace(sim::jit::CodeMemory& memory, const Stubs& stubs, const Context& context,
                                     const Trace& trace, Tier tier, void* const* entries);

}  // namespace sim::c166::jit
