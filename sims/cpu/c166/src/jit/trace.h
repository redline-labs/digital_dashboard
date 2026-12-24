// The path a trace follows: from its first instruction through jumps, calls and returns, one way at every branch.
//
// What an operand means depends on registers that hardly ever change: the data page pointers, where the register bank
// and the system stack are. A trace is made for one set of them (a Context) and used only while they hold, so that a
// 16-bit address in the code is one place in memory, known when the trace is made.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "c166/isa.h"
#include "c166/jit.h"
#include "c166/machine.h"

namespace sim::c166::jit {

// The guest's words a trace keeps in host registers: R0..R15 and these.
inline constexpr uint8_t kWordSp = 16, kWordMdl = 17, kWordMdh = 18, kWordMdc = 19;
inline constexpr size_t kWords = 20;

// What an ATOMIC or EXTend sequence does to the instruction at hand.
struct ExtState {
    uint8_t left = 0;  // instructions of it to go, this one included
    bool regs = false;
    ExtKind kind = ExtKind::None;
    bool known = false;  // `value` is; else it came from a register
    uint16_t value = 0;
};

// Where an operand is.
struct Place {
    enum class Kind : uint8_t {
        Never,     // only the interpreter handles it
        Word,      // the guest word `index`
        Constant,  // reads as `value`
        Memory,    // `offset` in Core
        Device,    // the register at `address`, through the machine
        Psw,       // (reads)
        Dpp,       // (writes) a page pointer: translated as long as it stays what it is, `value`
        Discard,   // (writes) nothing is stored
        Dynamic,   // through a pointer
    };
    Kind kind = Kind::Never;
    bool high = false;   // a byte operand: the word's upper half
    bool whole = false;  // a byte written here clears the word's other half
    uint8_t index = 0;
    uint16_t value = 0;
    int32_t offset = 0;
    uint32_t address = 0;
};

enum class Use : uint8_t { Read, Write };

Place find_place(const Machine& machine, const Context& context, const Operand& operand, const ExtState& ext, bool byte,
                 Use use, uint32_t pc);

// Whether the system stack is plain memory, all of it, where it may be used.
bool stack_in_memory(const Machine& machine, const Context& context);

// How the path goes on after an instruction.
enum class Flow : uint8_t {
    Next,      // to the next instruction of the path (a jump or call was followed)
    Taken,     // a conditional branch, assumed taken
    NotTaken,  // the same, assumed not taken
    Return,    // a return whose call is on the path: assumed to go back there
    Dynamic,   // the path ends here, going to an address known only at run time
};

struct Step {
    uint32_t pc = 0;
    Insn insn;
    Flow flow = Flow::Next;
    uint32_t return_to = 0;
};

struct Path {
    std::vector<Step> steps;
    bool ends_dynamic = false;
    uint32_t next = 0;  // where it goes on, unless it ends_dynamic
};

constexpr uint32_t next_pc(uint32_t pc, const Insn& in) {
    return (pc & 0xFF'0000) | uint16_t(pc + 2u * in.words);
}

// Empty if the first instruction is one only the interpreter runs. `bias`: by code word, 0x80 and up means usually taken.
Path select_path(Machine& machine, const Context& context, std::span<const uint8_t> bias, uint32_t head, Tier tier);

}  // namespace sim::c166::jit
