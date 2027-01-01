// What the hosts' assemblers share on top of asmjit: its errors, finished code's way into CodeMemory, and the
// bookkeeping of a block as it is emitted.
#pragma once

#include <asmjit/core.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "jit/block_assembler.h"

namespace sim::mcore::jit {

// The emit calls are not checked one by one: the first that fails is kept here, for throw_if_failed().
class RecordingErrorHandler final : public asmjit::ErrorHandler {
   public:
    void handle_error(asmjit::Error error, const char* message, asmjit::BaseEmitter* origin) override;

    void clear();
    void throw_if_failed(const char* what) const;

   private:
    bool failed_ = false;
    std::string message_;
};

// Throws JitError, which names `what`, on an error.
void require_ok(asmjit::Error error, const char* what);

// Copies the code to the next address of `memory`, which it returns.
std::expected<void*, AllocationError> install_code(asmjit::CodeHolder& code, CodeMemory& memory);
// The same for .text there and the section `cold` at the memory's cold end. Every absolute target has to be within a
// 32-bit displacement of where the code lands. Returns .text's address.
std::expected<void*, AllocationError> install_split_code(asmjit::CodeHolder& code, asmjit::Section* cold,
                                                         CodeMemory& memory);

// A way out of the main path, emitted after it. It starts from the host's registers as they were at the branch.
struct PendingExit {
    enum class Kind : uint8_t {
        Jump,            // to target_pc, through `link`
        MemoryFallback,  // the helper makes an access that is not plain; the next instruction follows through `link`
        PageBufferMiss,  // a PageBufferCheck's other side, then back to `resume`
        HelperInstead,   // the helper runs the instruction after all, and the block ends
    };

    Kind kind = Kind::Jump;
    asmjit::Label label;
    uint32_t instruction_index = 0;
    uint32_t target_pc = 0;
    ChainLink* link = nullptr;
    // What the exit brings memory to, and what the main path had there at the branch.
    CostTotals totals;
    CostTotals totals_in_memory;
    PageBufferLines lines{};
    PageBufferLines lines_in_memory{};
    PendingHistory history;   // not in memory at the branch
    uint32_t host_state = 0;  // the host's own (note_exit_host_state())

    HelperCall helper;

    // Jump
    bool history_reset = false;
    SeqTable taken_by_seq;

    // MemoryFallback: a single load may find its data in the flash, and then goes back to `resume`
    asmjit::Label resume;
    uint32_t load_size = 0;
    uint32_t load_register = 0;
    CachedAccess cached_access = CachedAccess::None;
    bool dynamic_pair = false;

    PageBufferCheck check;  // PageBufferMiss
};

// What brings memory from one point's totals and lines to another's.
struct CostUpdate {
    struct Addition {
        int32_t offset = 0;  // in CostState
        uint64_t amount = 0;
    };
    struct LineStore {
        int32_t offset = 0;
        uint32_t line = 0;
    };

    int64_t cycles = 0;  // (a fold takes some back)
    std::vector<Addition> additions;
    std::vector<LineStore> line_stores;
};

CostUpdate cost_update(const CostTotals& in_memory, const CostTotals& target, const PageBufferLines& lines_in_memory,
                       const PageBufferLines& lines);

// The offsets in CostState.
inline constexpr int32_t kCostFetchOffPageOffset = offsetof(CostState, flash_fetch_off_page);
inline constexpr int32_t kCostDataOffPageOffset = offsetof(CostState, flash_data_off_page);
inline constexpr int32_t kCostBufferLinesOffset = offsetof(CostState, buffer_lines);
inline constexpr int32_t kCostFetchLineOffset = offsetof(CostState, fetch_line);
inline constexpr int32_t kCostFlowPendingOffset = offsetof(CostState, flow_pending);
inline constexpr int32_t kCostFlowHeldOffset = offsetof(CostState, flow_held);
inline constexpr int32_t kCostPrefetchLineOffset = offsetof(CostState, prefetch_line);
inline constexpr int32_t kCostPrefetchedOffset = offsetof(CostState, prefetched);
inline constexpr int32_t kCostPrefetchPendingOffset = offsetof(CostState, prefetch_pending);
inline constexpr int32_t kCostDataWaysOffset = offsetof(CostState, data_ways);
inline constexpr int32_t kCostSeqOffset = offsetof(CostState, seq);
inline constexpr int32_t kCostPairOffset = offsetof(CostState, pair);
inline constexpr int32_t kCostBusPhaseOffset = offsetof(CostState, bus_phase);
inline constexpr int32_t kCostLrwReadOffset = offsetof(CostState, lrw_read);
inline constexpr int32_t kCostPrevMemOffset = offsetof(CostState, prev_mem);
inline constexpr int32_t kCostFillStreakOffset = offsetof(CostState, fill_streak);
inline constexpr int32_t kCostSinceOffset = offsetof(CostState, since_access);
inline constexpr int32_t kCostDataLineOffset = offsetof(CostState, data_line);
inline constexpr int32_t kCostBusyFreshOffset = offsetof(CostState, busy_fresh);
inline constexpr int32_t kCostLoopLineOffset = offsetof(CostState, loop_line);
inline constexpr int32_t kCostOverlapOffset = offsetof(CostState, overlap);
inline constexpr int32_t kCostOverlapLineOffset = offsetof(CostState, overlap_line);

inline int32_t buffer_line_offset(uint32_t buffer) {
    return kCostBufferLinesOffset + int32_t(buffer * sizeof(uint32_t));
}

// How far the block has been emitted, apart from the host's code. The code adds to the counts in memory and does not
// store them, so that what a helper adds stays; what only the run decides it adds where that happens.
struct BlockProgress {
    BlockPlan plan;
    uint32_t index = 0;
    InstructionCharge charge{};  // the current instruction's
    // Since the block's start: through the current instruction, through the one before, and what the code so far has
    // added to memory. Then the same for the page buffers, as far as the translation knows them.
    CostTotals accounted{};
    CostTotals accounted_before{};
    CostTotals in_memory{};
    PageBufferLines lines{};
    PageBufferLines lines_before{};
    PageBufferLines lines_in_memory{};
    std::vector<PendingExit> exits{};
    bool out_of_chain_links = false;  // finish() reports the code memory as full

    void begin(const BlockPlan& block_plan);
    void advance(uint32_t instruction_index, const InstructionCharge& cost);

    ChainLink* allocate_chain_link();  // null: there are none left

    // What brings memory there, which then counts as done on the main path.
    CostUpdate catch_up(const CostTotals& target, const PageBufferLines& target_lines);
    // What a helper has to find: all before the instruction, and its first cycle.
    CostTotals totals_for_helper() const;
    // Memory has the truth then, and the lines are not known.
    void forget_after_helper();
    void note_checked(const PageBufferCheck& check);

    uint32_t pc_of(uint32_t instruction_index) const {
        return plan.start_pc + instruction_index * kInstructionSize;
    }
    uint32_t pc() const {
        return pc_of(index);
    }
    uint32_t end_pc() const {
        return pc_of(plan.instruction_count);
    }
};

// The part of an assembler that is the same for every host: a block's exits.
class HostBlockAssembler : public BlockAssembler {
   protected:
    // ---------------------------------------------------------------------- what the host emits
    virtual asmjit::Label new_label() = 0;
    virtual void bind(const asmjit::Label& label) = 0;
    virtual void apply_cost_update(const CostUpdate& update) = 0;
    // The end of an exit, with the guest's state written back: into the next block, or Outcome::Jumped. A null link is
    // one that could not be allocated, in a block that is never finished.
    virtual void leave_through_link(uint32_t target_pc, ChainLink* link) = 0;
    virtual void emit_memory_fallback(const PendingExit& fallback) = 0;
    virtual void emit_page_buffer_miss(const PendingExit& miss) = 0;
    virtual void emit_helper_instead(const PendingExit& exit) = 0;
    // A taken exit's history: the fold that CostState::seq decides, then the reset.
    virtual void emit_exit_history(const PendingExit& exit) = 0;

    // The guest's values that the host holds back: what an exit notes of them, and writing them back on it and before
    // the main path leaves.
    virtual uint32_t note_exit_host_state() = 0;
    virtual void write_back_for_exit(const PendingExit& exit) = 0;
    virtual void write_back_before_leaving() = 0;
    virtual void store_history_before_leaving() = 0;

    // ---------------------------------------------------------------------- exits
    // The helper runs the current instruction after all.
    const PendingExit& add_helper_instead(const HelperCall& helper);
    // The current access's, which the host completes and adds.
    PendingExit make_memory_fallback(const MemoryAccess& access);
    // To target_pc after the current instruction.
    const PendingExit& add_jump_exit(uint32_t target_pc);
    // The same on the main path.
    void leave_for(uint32_t target_pc);
    void emit_pending_exit(const PendingExit& exit);

    BlockProgress progress_;
    PendingHistory pending_history_;  // not yet stored on the main path

   private:
    PendingExit make_exit(PendingExit::Kind kind);
};

}  // namespace sim::mcore::jit
