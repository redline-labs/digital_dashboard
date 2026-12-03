// The Cortex-A9 JIT: blocks of decoded instructions as AArch64 code (asmjit a64).
//
// A block is up to kMaxBlockInstructions instructions from one 4 KB page in one instruction set, ending at the first
// instruction ends_block() names (armv7/isa.h). It is keyed by its virtual address with the Thumb bit in bit 0, and
// belongs to the physical page it was translated from: the engine runs it only where the pc translates to that page
// now. The blocks are the machine's, shared by its cores; each core enters them with its own Context.
//
// IT blocks never reach generated code: IT ends a block, and a block is entered only when ITSTATE is clear, so the
// instructions an IT governs are interpreted. Every instruction in a block is therefore unconditional or carries its
// own ARM condition, and a 16-bit Thumb instruction that sets the flags outside an IT block always sets them.
//
// The guest registers live in the CpuState; a block keeps the CPSR and the core registers it uses most in host
// registers, loaded at its body and written back at every exit and around every step-helper call. The integer data
// processing without a register-specified shift, MOVW/MOVT, the single loads and stores, the branches, the scalar
// VFP, Advanced SIMD's f32 add, subtract and multiply, and its loads and stores of multiple structures (below) have a
// native form; everything else is run by the step helper, which calls execute_insn. A load or store looks its page up in the
// core's software TLB inline; on a miss (a device, an unaligned access, a fault, a watched page, a page of code, a
// global monitor that a store may clear) the whole instruction goes to the step helper instead -- nothing has been done
// yet, so the interpreter runs it as if the block were not there.
//
// The engine loop is the machine's run_jit: the cycle limit, interrupts and pc watches are checked before each block,
// and a block is entered only when all its instructions fit before the core's limit, so no check inside it could have
// fired. Only a step-helper instruction can change that (a device access moves the limit or raises an interrupt input,
// a store drops code, the instruction branches, traps or changes the CPSR); the helper then says to leave, with the
// CpuState already where the interpreter would leave it.
//
// Chaining: a block that ends in a native branch or falls through goes straight into the next block when the table
// holds one for that pc and Thumb bit, translated from the page the pc translates to now, that ends within the budget
// (the core's limit). A block whose last instruction went through the step helper always returns to the loop.
//
// The VFP runs on the host's own floating point: AArch64's arithmetic, compares and conversions are ARM's to the bit
// (NaN propagation, the default NaN, tininess before rounding) and its FPSR flags sit at the FPSCR's positions. So an
// instruction is native only when the FPSCR's mode is the one the host runs generated code in -- round to nearest, no
// FZ, no DN; anything else goes to the helper. The flags accumulate in the host's FPSR across a block: a block with
// such an instruction clears it on entry and after each helper call (the host's own code raises flags too), and ORs
// it into the guest's FPSCR wherever it hands the CpuState back.
//
// Advanced SIMD floating point runs in ARM's "standard FPSCR value" (flush to zero, default NaN), which is an FPCR
// value on the host: a run of those instructions sets it and the next other instruction puts zero back, as does every
// exit and helper call, so no host code ever runs in it.
//
// On hosts other than AArch64 host_supported() is false and the machine runs the block engine instead.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "armv7/cpu_state.h"
#include "armv7/isa.h"
#include "common/jit/code_memory.h"

namespace sim::armv7 {
struct SoftTlb;
}

namespace sim::armv7::jit {

inline constexpr int kMaxBlockInstructions = 32;

struct Context;
struct Block;

// Runs `insn` (at `pc`, the k-th of its block, 0-based) through execute_insn: 0 = the block may go on (pc is pc +
// length), 1 = leave (the CpuState holds the pc and the counts).
using StepHelper = uint32_t (*)(Context*, const Insn* insn, uint32_t pc, uint32_t k);
using Entry = void (*)(Context*);

// What a chained exit reads of the next block (the table holds these).
struct ChainEntry {
    uint32_t key = 0;      // the virtual address | the Thumb bit
    uint32_t pa_page = 0;  // physical address >> 12
    uint32_t count = 0;
    uint32_t pad = 0;
    void* body = nullptr;
    Block* block = nullptr;
};

inline constexpr uint32_t kChainTableBits = 14;
inline constexpr uint32_t kChainTableSize = 1u << kChainTableBits;  // by (key >> 1), direct-mapped

struct Context {
    CpuState* state = nullptr;
    SoftTlb* const* soft = nullptr;  // the core's current software-TLB set (it changes only in a step helper)
    uint64_t start_cycles = 0;       // CpuState::cycles when the running block was entered
    uint64_t start_instructions = 0;
    StepHelper step = nullptr;
    void* env = nullptr;                 // the core
    ChainEntry* const* table = nullptr;  // kChainTableSize entries, null where nothing is translated
    uint64_t budget = 0;                 // a chained block runs only if it ends by here (the core's limit)
    uint64_t block_end = 0;              // where the running block ends
    const unsigned* monitors = nullptr;  // the machine's count of set global monitors: a store with any set is slow
    uint32_t vfp = 0;                    // kVfpEnabledBit, kVfpNativeBit, for the CpuState as it is now
};

// What a native VFP instruction may assume, set by the engine loop before each block. Within a block nothing changes
// what it depends on: every instruction that can (VMSR, MCR, MSR, CPS, an exception return) ends its block, and an
// exception leaves the block.
inline constexpr uint32_t kVfpEnabledBit = 0;  // VFP instructions execute (vfp_enabled)
inline constexpr uint32_t kVfpNativeBit = 1;   // ...and the FPSCR's DN, FZ and RMode are clear: the host's own mode

inline constexpr int32_t kCtxState = int32_t(offsetof(Context, state));
inline constexpr int32_t kCtxSoft = int32_t(offsetof(Context, soft));
inline constexpr int32_t kCtxStartCycles = int32_t(offsetof(Context, start_cycles));
inline constexpr int32_t kCtxStartInstructions = int32_t(offsetof(Context, start_instructions));
inline constexpr int32_t kCtxStep = int32_t(offsetof(Context, step));
inline constexpr int32_t kCtxTable = int32_t(offsetof(Context, table));
inline constexpr int32_t kCtxBudget = int32_t(offsetof(Context, budget));
inline constexpr int32_t kCtxBlockEnd = int32_t(offsetof(Context, block_end));
inline constexpr int32_t kCtxMonitors = int32_t(offsetof(Context, monitors));
inline constexpr int32_t kCtxVfp = int32_t(offsetof(Context, vfp));
inline constexpr int32_t kChainKey = int32_t(offsetof(ChainEntry, key));
inline constexpr int32_t kChainPaPage = int32_t(offsetof(ChainEntry, pa_page));
inline constexpr int32_t kChainCount = int32_t(offsetof(ChainEntry, count));
inline constexpr int32_t kChainBody = int32_t(offsetof(ChainEntry, body));

struct Block {
    ChainEntry chain;
    Entry entry = nullptr;
    uint32_t key = 0;  // va | thumb
    uint32_t pa = 0;
    std::vector<Insn> insns;  // the helper calls point into it: it stays where it is while the code can run
    uint32_t native = 0;
    uint32_t helpers = 0;

    uint32_t va() const {
        return key & ~1u;
    }
    bool thumb() const {
        return (key & 1u) != 0;
    }
    uint32_t count() const {
        return uint32_t(insns.size());
    }
};

bool host_supported();

// Translates `insns` (consecutive from virtual `key & ~1`, physical `pa`) into `memory`. Null when the memory is full.
std::unique_ptr<Block> translate(sim::jit::CodeMemory& memory, uint32_t key, uint32_t pa, std::vector<Insn> insns);

struct JitStatistics {
    uint64_t translated = 0;
    uint64_t dropped = 0;
    uint64_t blocks_run = 0;
    uint64_t interpreted = 0;  // instructions run outside blocks (the limit near, a watch set, an IT block)
    uint64_t native = 0;       // instructions translated natively, and through the helper
    uint64_t helpers = 0;
    uint64_t resets = 0;  // the code memory filled and was emptied
};

class JitCache {
   public:
    explicit JitCache(size_t code_bytes = size_t(64) << 20) : memory_(code_bytes) {
    }

    // The block for `key` at physical `pa`, or null if none is translated (or it was translated from another page).
    // A block found past the table takes its slot back: the table holds the blocks last run, which is what a chained
    // exit needs to find. Filled only by translation, it soon held only the last ones translated.
    Block* find(uint32_t key, uint32_t pa) {
        ChainEntry*& slot = table_[(key >> 1) & (kChainTableSize - 1)];
        if (slot && slot->key == key && slot->pa_page == (pa >> 12)) {
            return slot->block;
        }
        auto it = blocks_.find(key);
        if (it == blocks_.end() || (it->second->pa >> 12) != (pa >> 12)) {
            return nullptr;
        }
        slot = &it->second->chain;
        return it->second.get();
    }
    ChainEntry* const* table() const {
        return table_.data();
    }
    // Translates and keeps a block; null if it cannot (the memory is full even after a reset).
    Block* insert(uint32_t key, uint32_t pa, std::vector<Insn> insns);
    // The physical page was written: its blocks go (a running block leaves at its next helper, which sees the drop).
    void drop_page(uint32_t page);
    void clear();
    // frees the dropped blocks (between blocks only)
    void collect() {
        dropped_.clear();
    }

    JitStatistics stats;

   private:
    void unlink(const Block& block);

    sim::jit::CodeMemory memory_;
    std::vector<ChainEntry*> table_ = std::vector<ChainEntry*>(kChainTableSize, nullptr);
    std::unordered_map<uint32_t, std::unique_ptr<Block>> blocks_;   // by key
    std::unordered_map<uint32_t, std::vector<uint32_t>> by_page_;  // physical page -> keys
    std::vector<std::unique_ptr<Block>> dropped_;
};

}  // namespace sim::armv7::jit
