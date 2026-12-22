// From a trace's intermediate form to host code (emit_x86_64.cpp is the only backend).
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "avr/core.h"
#include "avr/jit.h"
#include "common/jit/code_memory.h"
#include "jit/ir.h"

namespace sim::avr::jit {

// A trace's way out that can jump straight to another trace once there is one.
struct Link {
    uint32_t* jump = nullptr;  // the 32-bit displacement of a jump; initially 0, which goes to the engine
    uint16_t target = 0;
    Tier tier = Tier::Long;  // its own trace's, and so the target's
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
    void* leave = nullptr;       // back out of `enter`, with core->s.pc and the rest of the guest state stored
    void* no_trace = nullptr;    // what Core::Jit::entry holds for an address without a trace
};

Stubs emit_stubs(sim::jit::CodeMemory& memory);

// nullptr if the code memory is full.
std::unique_ptr<Compiled> emit_trace(sim::jit::CodeMemory& memory, const Stubs& stubs, const Core& core,
                                     const Trace& trace, Tier tier);

}  // namespace sim::avr::jit
