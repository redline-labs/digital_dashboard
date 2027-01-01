// What a block's native code, the C++ that it calls and the engine that runs it agree on. Generated code reads and
// writes these at their offsets.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "mcore/cost.h"
#include "mcore/cpu_state.h"
#include "mcore/isa.h"

namespace sim::mcore {
class Machine;
}

namespace sim::mcore::jit {

// How a block ended, or an instruction that C++ ran for it: a block returns it in the result register as the helper
// left it there, so that nothing translates between the two.
enum class Outcome : uint32_t {
    Continue = 0,  // the block goes on; of a block that ends with a helper, as Jumped
    Jumped = 1,    // the run goes on at BlockContext::next_pc
    Stopped = 2,   // the run ends with BlockContext::stop
};

// What native code may do itself in a page of the plain memory.
inline constexpr uint8_t kPlainLoad = 1;
inline constexpr uint8_t kPlainStore = 2;

// Memory whose loads and stores, where the page allows them, are big-endian loads and stores of the host's bytes and
// nothing else: no device, no hook, no fault, no decoded code. Native code makes those itself, and hands every other
// one to the helper.
//
// The pages and the barrier are read when the code runs, so they can change at any time. The pointers must stay valid,
// and what they are for the same, for as long as two of these compare equal.
struct PlainMemory {
    uint8_t* bytes = nullptr;  // the host's, of `base`
    uint32_t base = 0;
    uint32_t size = 0;  // whole pages
    const uint8_t* pages = nullptr;  // kPlainLoad | kPlainStore each
    uint32_t page_shift = 0;
    const uint8_t* store_barrier = nullptr;  // while it is not 0 every store is the helper's: one ends the run then
    // The flash, with pages of the same size, for loads that fall outside the memory above. Size 0: none.
    const uint8_t* rom_bytes = nullptr;
    uint32_t rom_base = 0;
    uint32_t rom_size = 0;
    const uint8_t* rom_pages = nullptr;

    bool operator==(const PlainMemory&) const = default;
};

struct BlockContext;

using NativeBlock = uint32_t (*)(BlockContext* context);  // returns an Outcome
// The host's shared code that runs `block`.
using Trampoline = uint32_t (*)(BlockContext* context, NativeBlock block);

// Where an exit with a target known at translation goes. The engine fills it the first time the exit comes back to it;
// from then on native code jumps straight to the target's, and a drop of any block unfills every link. The links are
// kept outside the code memory, which is never writable where it runs.
struct ChainLink {
    NativeBlock entry = nullptr;  // not filled: the host's code that goes back to the engine
    uint64_t required_cycles = 0;  // the target's (Block::Native), which have to fit before the limit
    uint32_t target_pc = 0;
    uint32_t listed_as_filled = 0;  // the translator's
    // A host may patch the jump itself instead of going through `entry`: where it is, and where it goes while the link
    // is not filled.
    uint32_t* patch_site = nullptr;
    uint32_t* unfilled_site = nullptr;
};

// Where a jump to a target known only as it runs goes, by the target's pc. The engine fills the table as it runs
// blocks, and a drop empties it. An odd pc is an empty entry.
struct JumpTableEntry {
    uint32_t pc = 1;
    uint32_t unused = 0;
    NativeBlock entry = nullptr;
    uint64_t required_cycles = 0;
    uint64_t unused_too = 0;
};
static_assert(sizeof(JumpTableEntry) == 32, "native code finds an entry by shifting");

inline constexpr uint32_t kJumpTableEntries = 1u << 14;

constexpr uint32_t jump_table_index(uint32_t pc) {
    return (pc >> 1) & (kJumpTableEntries - 1);
}

// One run of native blocks.
struct BlockContext {
    CpuState* state = nullptr;
    Machine* machine = nullptr;
    uint32_t next_pc = 0;
    Stop stop{};
    uint8_t* plain_bytes = nullptr;  // PlainMemory's pointers
    const uint8_t* plain_pages = nullptr;
    const uint8_t* plain_store_barrier = nullptr;
    const uint8_t* plain_rom_bytes = nullptr;
    const uint8_t* plain_rom_pages = nullptr;
    uint64_t limit = 0;  // of CpuState::cycles
    const JumpTableEntry* jump_table = nullptr;
    ChainLink* unfilled_link = nullptr;  // of the exit that came back to the engine, if it has one
    CostState* cost_state = nullptr;
};

// Runs one instruction in C++, given as the bits of its Insn. Returns an Outcome. There is one for each operation, so
// that the call does not choose among them again.
using InstructionHelper = uint32_t (*)(BlockContext* context, uint64_t insn_bits, uint32_t pc);
using InstructionHelpers = std::array<InstructionHelper, size_t(Op::Count_)>;

}  // namespace sim::mcore::jit
