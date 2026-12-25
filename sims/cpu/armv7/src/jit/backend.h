// What a host's backend (translator_aarch64.cpp, translator_x86_64.cpp) gives the code cache.
#pragma once

#include <asmjit/core.h>

#include <cstdint>

#include "armv7/jit.h"

namespace sim::armv7::jit {

// Where the block's code can be entered, from its start.
struct Offsets {
    uint64_t body = 0;
    uint64_t checked = 0;  // x86-64 only (ChainEntry::checked)
};

// The code every block shares; `context_offset` is where a core's Context lies from its CpuState.
Stubs emit_stubs(sim::jit::CodeMemory& memory, int32_t context_offset);

// The code of `block`, whose key, pa and insns are set. `page`: the host's view of the page it is on, for literals
// (null: read them when they are run).
void emit(asmjit::CodeHolder& code, const Stubs& stubs, Block& block, const uint8_t* page, Offsets* offsets);

// Runs `block` from its instruction `k` on the core `ctx` belongs to, and what it chains to, until something leaves.
void enter(const Stubs& stubs, const Block& block, uint32_t k, Context& ctx);

// Puts finished code into the code memory: where it runs, or null when it does not fit.
std::byte* install(sim::jit::CodeMemory& memory, asmjit::CodeHolder& code);

}  // namespace sim::armv7::jit
