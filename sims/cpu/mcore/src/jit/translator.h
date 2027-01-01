// Turns a block's instructions into native code in its own code memory, and keeps the links between the blocks.
//
// Each instruction becomes its native form (jit/native_forms.h) where there is one and it is certain to do and to cost
// the same, and otherwise a call of its helper.
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <vector>

#include "jit/block_assembler.h"
#include "jit/native_forms.h"

namespace sim::mcore::jit {

struct SourceInstruction {
    Insn insn;
    NativeForm form;
    const uint8_t* literal = nullptr;  // that it reads, where it stays readable for as long as the code; else null
    // Its address was none of the plain memory's at the translation. A helper in the block is then better than native
    // code that always leaves it. Either does the same.
    bool off_plain_memory = false;
};

struct BlockSource {
    uint32_t start_pc = 0;
    std::span<const SourceInstruction> instructions;
    const PlainMemory* plain_memory = nullptr;  // null: every access is a helper's
    CostModel* cost_model = nullptr;  // the code holds its address, and is right while its configuration and mode stay
};

class Translator {
   public:
    // Null: the host has no assembler. Throws JitError if it gives no memory.
    static std::unique_ptr<Translator> make(size_t code_bytes, const InstructionHelpers& helpers);

    // AllocationError: nothing has been translated, and there is room after a reset(). Throws JitError for a block that
    // the host's assembler cannot do.
    std::expected<NativeBlock, AllocationError> translate(const BlockSource& source);
    // With the cache on and the code not in it the block engine has to run.
    static bool translatable(const CostModel& model) {
        return !model.mode().enabled || model.mode().code_cached;
    }
    // Forgets every block and link.
    void reset();

    uint32_t run(NativeBlock block, BlockContext* context) const { return trampoline_(context, block); }

    void fill_link(ChainLink& link, NativeBlock block, uint64_t required_cycles);
    void unfill_links();
    // Where native code enters a block: what links and the jump table hold.
    NativeBlock chain_entry(NativeBlock block) const;
    NativeBlock block_of_chain_entry(NativeBlock entry) const;

    struct Totals {
        uint64_t native_instructions = 0;
        uint64_t helper_instructions = 0;
    };
    const Totals& totals() const { return totals_; }
    size_t code_bytes() const { return memory_.used_bytes() + memory_.cold_used_bytes(); }

   private:
    Translator(size_t code_bytes, const InstructionHelpers& helpers, std::unique_ptr<BlockAssembler> assembler);

    bool is_native(const BlockSource& source, uint32_t index) const;
    void emit(const SourceInstruction& instruction, uint32_t pc, const HelperCall& helper);

    CodeMemory memory_;
    ChainLinkPool links_;
    std::vector<ChainLink*> filled_;
    const InstructionHelpers& helpers_;
    std::unique_ptr<BlockAssembler> assembler_;
    Trampoline trampoline_ = nullptr;
    Totals totals_;
};

}  // namespace sim::mcore::jit
