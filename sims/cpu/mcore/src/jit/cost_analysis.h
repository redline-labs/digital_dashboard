// What each instruction of a block takes, worked out from the cost model (mcore/cost.h) as the block is emitted: every
// figure is the model's. What it remembers of the instructions before (CostState) is followed as far as the block shows
// it, and where it is not known the code looks at CostState as it runs.
#pragma once

#include <cstdint>
#include <optional>

#include "jit/block_assembler.h"
#include "mcore/isa.h"

namespace sim::mcore::jit {

class CostAnalysis {
   public:
    // `plain_cached`: the cache holds the plain memory.
    CostAnalysis(const CostModel& model, bool plain_cached)
        : model_(model), mode_(model.mode()), plain_cached_(plain_cached) {}

    InstructionCharge charge(const Insn& insn, uint32_t pc, InstructionForm form);
    // What the last one leaves, for memory to get as the next starts or the block ends.
    HistoryCommit take_commit();

   private:
    void forget();
    void charge_data(const Insn& insn, uint32_t pc, InstructionCharge& charge, uint32_t& cycles) const;
    int32_t taken_delta(const Insn& insn, uint32_t pc, InstructionCharge& charge) const;
    void charge_literal(const Insn& insn, uint32_t pc, InstructionCharge& charge, uint32_t& cycles);
    void charge_history(const Insn& insn, uint32_t pc, InstructionCharge& charge, uint32_t& cycles);
    void commit_since(Op op, InstructionCharge& charge, HistoryCommit& commit);
    void charge_fetch_line(uint32_t pc, InstructionCharge& charge);
    void charge_prefetch(uint32_t pc, InstructionCharge& charge);
    void charge_uncached(uint32_t address, bool fetch, InstructionCharge& charge, uint32_t& cycles);
    const uint8_t* presence_of(uint32_t address) const;

    const CostModel& model_;
    CacheMode mode_;
    bool plain_cached_;
    PageBufferLines lines_;

    // CostState before the next instruction, where it is known.
    std::optional<uint32_t> fetch_line_;
    std::optional<uint32_t> prefetch_line_;
    std::optional<uint32_t> seq_;
    uint32_t seq_increments_ = 0;  // since it was last not known
    std::optional<uint32_t> pair_;
    std::optional<uint32_t> prev_mem_;
    std::optional<uint32_t> since_;
    bool bus_phase_is_zero_ = false;
    HistoryCommit pending_;
};

// An instruction that loads, stores or reads a literal.
bool accesses_data(Op op);

}  // namespace sim::mcore::jit
