// The path a trace follows: from its first instruction through branches, calls and returns, one way at each.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "e200/isa.h"
#include "e200/trace_jit.h"

namespace sim::e200::jit {

// How the path goes on after an instruction.
enum class Flow : uint8_t {
    Next,      // to the path's next instruction, whatever happens (an unconditional branch was followed)
    Taken,     // a conditional branch, assumed taken
    NotTaken,  // the same, assumed not taken
    Return,    // a return whose call is on the path, assumed to go back there; conditional: assumed taken
    Dynamic,   // the path ends here, at an address known only when it runs; conditional: assumed taken
};

struct Step {
    uint32_t pc = 0;
    Insn insn;
    Flow flow = Flow::Next;
    uint32_t to = 0;  // where it goes on, unless Dynamic
};

struct Path {
    std::vector<Step> steps;
    std::vector<uint32_t> pages;  // the physical pages (address >> 12) its code is in
    bool ends_dynamic = false;
    uint32_t next = 0;  // where it goes on, unless it ends_dynamic
};

inline constexpr size_t kBiasEntries = size_t(1) << 14;
constexpr size_t bias_index(uint32_t pc) {
    return (pc >> 2) & (kBiasEntries - 1);
}

// Cycles the instruction takes if nothing goes wrong.
constexpr uint32_t cost_of(const Insn& in) {
    return in.op == Op::Lmw || in.op == Op::Stmw ? 32u - in.d : 1u;
}

// A branch that waits for both CTR and a CR bit.
constexpr bool two_conditions(const Insn& in) {
    return (in.op == Op::Bc || in.op == Op::Bclr) && (in.d & 0x14) == 0;
}
constexpr bool conditional(const Insn& in) {
    return in.op == Op::Bcctr ? (in.d & 0x10) == 0
                              : (in.op == Op::Bc || in.op == Op::Bclr) && (in.d & 0x14) != 0x14;
}

struct Fetched {
    Insn insn;
    uint32_t page = 0;  // physical
};
using Fetch = std::function<std::optional<Fetched>(uint32_t pc)>;

// Empty if the first instruction cannot be fetched. `bias`: by bias_index, 0x80 and up: usually taken.
Path select_path(const Fetch& fetch, std::span<const uint8_t> bias, uint32_t head, Tier tier);

}  // namespace sim::e200::jit
