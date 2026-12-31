// What generated code and the engine share.
//
// Generated code runs with the guest in host registers (src/jit/jit_cache.cpp) from a block to the next, jumping between
// them itself. It comes back when the cycles run out, at a pc that is not translated, and when a step says so.
#pragma once

#include <cstddef>
#include <cstdint>

#include "hcs12/cpu_state.h"
#include "hcs12/isa.h"
#include "hcs12/memmap.h"

namespace sim::hcs12::jit {

// One instruction of a block, for when it is the interpreter's after all: it touched a device, or has no native form.
struct StepInfo {
    Insn insn;
    uint16_t pc = 0;
    uint32_t charged = 0;  // cycles taken off the budget for this instruction and the block's rest
    uint32_t after = 0;    // of those, the rest's
    bool goes = false;     // the block ends with it, and goes on where it says
};

// An access to a device, or to nothing, at an address that is in the instruction.
struct AccessInfo {
    uint16_t address = 0;
    uint16_t next = 0;   // the pc behind the instruction
    uint8_t size = 1;
    bool write = false;
    uint32_t after = 0;  // as in StepInfo
};

struct Context {
    CpuState* state = nullptr;
    FlatMemory* memory = nullptr;
    const uint64_t* irq_lines = nullptr;  // not 0: an interrupt waits
    int64_t budget = 0;   // cycles to the limit, less those the running block was charged; in a register but for a step
    uint64_t limit = 0;   // the environment's cycle limit, as of the last step
    void* env = nullptr;
    void* cache = nullptr;
    // Runs the instruction through execute_insn on `state`: 1 if generated code goes on.
    uint32_t (*step)(Context*, const StepInfo*) = nullptr;
    // What was read. What is to be written, and whether to stop after the instruction, are in FlatMemory.
    uint32_t (*access)(Context*, const AccessInfo*) = nullptr;
    Stop stop;
};

}  // namespace sim::hcs12::jit
