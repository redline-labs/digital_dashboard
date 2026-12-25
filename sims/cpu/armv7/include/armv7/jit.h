// The Cortex-A9 JIT: blocks of decoded instructions as the host's (asmjit). What is here is common to the hosts;
// src/jit/translator_aarch64.cpp and translator_x86_64.cpp say how each does it.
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
// The instructions firmware runs most have a native form; every other one is run by the step helper, which calls
// execute_insn. A load or store looks its page up in the core's software TLB inline. What that leaves out goes to a
// helper with nothing done yet, so the interpreter can run the instruction as if the block were not there: on x86-64
// first to the quick helper (Quick, below), which does a device's register, an unaligned access or an exclusive without
// a whole step, and to the step helper when that declines (a fault, a watched page, a page of code).
//
// The engine loop is the machine's run_jit: the cycle limit, interrupts and pc watches are checked before each block,
// and a block is entered only when all its instructions fit before the core's limit, so no check inside it could have
// fired. Only a step-helper instruction can change that (a device access moves the limit or raises an interrupt input,
// a store drops code, the instruction branches, traps or changes the CPSR); the helper then says to leave, with the
// CpuState already where the interpreter would leave it. A slice that ends inside a block goes on from there in the
// next one (Block::at, x86-64 only).
//
// Chaining: a block that ends in a native branch or falls through goes straight into the next block when the table
// holds one for that pc and Thumb bit, translated from the page the pc translates to now, that ends within the budget
// (the core's limit). A block whose last instruction may have changed what the next one means returns to the loop.
//
// The VFP runs on the host's floating point, so an instruction is native only when the FPSCR's mode is the one the host
// runs generated code in -- round to nearest, no FZ, no DN; anything else goes to the helper. Advanced SIMD runs in
// ARM's "standard FPSCR value" (flush to zero, default NaN) whatever the FPSCR says; no host code ever runs in that.
//
// On any other host, or an x86-64 one without BMI2, LZCNT and SSE4.1, host_supported() is
// false and the machine runs the block engine instead.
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
// What generated code asks of the machine without the cost of a whole step: an access its own path leaves out (above
// all a device's register), an exclusive, SEV. The Context's start_* give the time. False = it needs the step helper,
// and nothing has happened. `leave`: the block must be left after it.
enum class Quick : uint32_t { Load, Store, LoadExclusive, StoreExclusive, SendEvent };
using QuickHelper = bool (*)(Context*, uint32_t va, uint32_t size, Quick kind, uint32_t* value, bool* leave);

// What a chained exit reads of the next block (the table holds these).
struct ChainEntry {
    uint32_t key = 0;      // the virtual address | the Thumb bit
    uint32_t pa_page = 0;  // physical address >> 12
    uint32_t count = 0;
    uint32_t pad = 0;
    void* body = nullptr;
    Block* block = nullptr;
    void* checked = nullptr;  // x86-64: the body, after a look at whether the pc still translates to pa_page
};

inline constexpr uint32_t kChainTableBits = 14;
inline constexpr uint32_t kChainTableSize = 1u << kChainTableBits;  // by (key >> 1), direct-mapped

struct Context {
    CpuState* state = nullptr;
    SoftTlb* const* soft = nullptr;  // the core's current software-TLB set (it changes only in a step helper)
    uint64_t start_cycles = 0;       // CpuState::cycles when the running block was entered
    // (not beside start_cycles: a compiler loads the pair as one, which waits for the two stores before it to land)
    StepHelper step = nullptr;
    uint64_t start_instructions = 0;
    void* env = nullptr;                 // the core
    ChainEntry* const* table = nullptr;  // kChainTableSize entries, never null
    uint64_t budget = 0;                 // a chained block runs only if it ends by here (the core's limit)
    uint64_t block_end = 0;              // where the running block ends
    const bool* irq = nullptr;           // the core's interrupt inputs
    const bool* fiq = nullptr;
    const unsigned* monitors = nullptr;  // the machine's count of set global monitors: a store with any set is slow
    uint32_t vfp = 0;                    // kVfpEnabledBit, kVfpNativeBit, for the CpuState as it is now

    // ---- x86-64 only (jit/translator_x86_64.cpp)
    uint32_t flags = 0;      // N Z C V while generated code runs, as LAHF and SETO leave them
    uint32_t mxcsr = 0;      // scratch: the host's floating-point flags on their way to the FPSCR
    uint64_t end = 0;        // the cycle count at which the budget register reaches zero
    uint64_t lag = 0;        // CpuState::cycles - ::instructions
    uint64_t* bus_now = nullptr;  // the machine's time as a device sees it
    QuickHelper quick = nullptr;
    uint32_t leave = 0;           // the quick access just made ends the run after its instruction
    struct Link* link = nullptr;  // the exit the generated code left by, when it can be linked to the next block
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
inline constexpr int32_t kCtxIrq = int32_t(offsetof(Context, irq));
inline constexpr int32_t kCtxFiq = int32_t(offsetof(Context, fiq));
inline constexpr int32_t kCtxMonitors = int32_t(offsetof(Context, monitors));
inline constexpr int32_t kCtxVfp = int32_t(offsetof(Context, vfp));
inline constexpr int32_t kCtxFlags = int32_t(offsetof(Context, flags));
inline constexpr int32_t kCtxMxcsr = int32_t(offsetof(Context, mxcsr));
inline constexpr int32_t kCtxEnd = int32_t(offsetof(Context, end));
inline constexpr int32_t kCtxLag = int32_t(offsetof(Context, lag));
inline constexpr int32_t kCtxBusNow = int32_t(offsetof(Context, bus_now));
inline constexpr int32_t kCtxLeave = int32_t(offsetof(Context, leave));
inline constexpr int32_t kCtxLink = int32_t(offsetof(Context, link));
inline constexpr int32_t kChainKey = int32_t(offsetof(ChainEntry, key));
inline constexpr int32_t kChainPaPage = int32_t(offsetof(ChainEntry, pa_page));
inline constexpr int32_t kChainCount = int32_t(offsetof(ChainEntry, count));
inline constexpr int32_t kChainBody = int32_t(offsetof(ChainEntry, body));
inline constexpr int32_t kChainChecked = int32_t(offsetof(ChainEntry, checked));

// x86-64: an exit to a pc known when the block was translated. Its jump goes to a stub that leaves to the engine loop,
// until the loop has the block for that pc and points the jump at it.
struct Link {
    uint32_t key = 0;
    bool same_page = false;  // as the block it leaves: that page's translation holds for as long as the block runs
    uint32_t jump_offset = 0;
    uint32_t stub_offset = 0;
    std::byte* jump = nullptr;  // the jump's displacement
    std::byte* stub = nullptr;
    Block* to = nullptr;
};

struct Block {
    ChainEntry chain;
    Entry entry = nullptr;
    uint32_t key = 0;  // va | thumb
    uint32_t pa = 0;
    std::vector<Insn> insns;  // the helper calls point into it: it stays where it is while the code can run
    uint32_t native = 0;
    uint32_t helpers = 0;
    std::vector<Link> links;  // (its size is fixed before the code can run: Block::from and the code point into it)
    std::vector<Link*> from;  // the linked exits that enter this block
    std::vector<uint32_t> at;  // x86-64: where each instruction's code is from `code`, to be entered there
    const std::byte* code = nullptr;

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

// The code all blocks share (x86-64; AArch64 has none).
struct Stubs {
    int32_t context_offset = 0;
    void* enter = nullptr;
    void* leave = nullptr;
    void* leave_by_link = nullptr;
    void* step = nullptr;
    void* quick = nullptr;
};
// (from instruction `k`, which is 0 where Block::at is empty)
void enter(const Stubs& stubs, const Block& block, uint32_t k, Context& ctx);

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
    // `context_offset`: from a core's CpuState to its Context, in bytes (the same for every core).
    explicit JitCache(int32_t context_offset, size_t code_bytes = size_t(64) << 20);

    // The block for `key` at physical `pa`, or null if none is translated (or it was translated from another page).
    // A block found past the table takes its slot back: the table holds the blocks last run, which is what a chained
    // exit needs to find. Filled only by translation, it soon held only the last ones translated.
    Block* find(uint32_t key, uint32_t pa) {
        ChainEntry*& slot = table_[(key >> 1) & (kChainTableSize - 1)];
        if (slot->key == key && slot->pa_page == (pa >> 12)) {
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
    // `page`: the host's view of the page, from which a literal load is translated as the constant it loads
    // (null: not).
    Block* insert(uint32_t key, uint32_t pa, std::vector<Insn> insns, const uint8_t* page);
    void run(const Block& block, uint32_t k, Context& ctx) {
        enter(stubs_, block, k, ctx);
    }
    // Points `link`, the exit that left for `to`, at it. Both must be live (generation() unchanged since it left).
    void link(Link& link, Block& to);
    // Changes whenever blocks are dropped.
    uint64_t generation() const {
        return stats.dropped;
    }
    // The physical page was written: its blocks go (a running block leaves at its next helper, which sees the drop).
    void drop_page(uint32_t page);
    void clear();
    // frees the dropped blocks (between blocks only)
    void collect() {
        dropped_.clear();
    }

    JitStatistics stats;

   private:
    std::unique_ptr<Block> translate(uint32_t key, uint32_t pa, std::vector<Insn> insns, const uint8_t* page);
    void drop(std::unique_ptr<Block> block);
    void patch(const Link& link, const std::byte* to);

    sim::jit::CodeMemory memory_;
    int32_t context_offset_;
    Stubs stubs_;
    std::vector<ChainEntry*> table_;
    std::unordered_map<uint32_t, std::unique_ptr<Block>> blocks_;   // by key
    std::unordered_map<uint32_t, std::vector<uint32_t>> by_page_;  // physical page -> keys
    std::vector<std::unique_ptr<Block>> dropped_;
};

}  // namespace sim::armv7::jit
