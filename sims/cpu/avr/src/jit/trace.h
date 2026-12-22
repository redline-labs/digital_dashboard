// The path a trace follows: from its first instruction through jumps, calls and returns, one way at every branch.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "avr/core.h"
#include "avr/cpu.h"
#include "avr/jit.h"

namespace sim::avr::jit {

// How the path goes on after an instruction.
enum class Flow : uint8_t {
    Next,      // to the next instruction of the path (a jump or call was followed)
    Taken,     // a conditional branch or skip, assumed taken
    NotTaken,  // the same, assumed not taken
    Return,    // a RET whose CALL is on the path: assumed to go back there
    Dynamic,   // the path ends here, going to an address known only at run time
};

struct Step {
    uint16_t pc = 0;
    Insn insn;
    Flow flow = Flow::Next;
    uint16_t skip_words = 0;  // Taken skips: the words stepped over, which are also its extra cycles
    uint16_t return_to = 0;   // Return
};

struct Path {
    std::vector<Step> steps;
    bool ends_dynamic = false;
    uint16_t next = 0;  // where it goes on, unless it ends_dynamic
};

// Instructions only the interpreter runs; a path stops in front of them.
bool interpreter_only(const Core& core, const Insn& in);

// Empty if the first instruction is one of those. `bias`: by pc, 0x80 and up means usually taken.
Path select_path(const Core& core, DecodeCache& cache, const std::array<uint8_t, kFlashWords>& bias, uint32_t head,
                 Tier tier);

}  // namespace sim::avr::jit
