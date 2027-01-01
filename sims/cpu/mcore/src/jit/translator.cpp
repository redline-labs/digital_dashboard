#include "jit/translator.h"

#include <bit>
#include <optional>
#include <utility>

#include "jit/cost_analysis.h"
#include "mcore/memory_map.h"

namespace sim::mcore::jit {

namespace {

// A block of a few instructions takes some hundred bytes and has a few exits.
constexpr size_t kCodeBytesPerLink = 64;

bool is_dynamic_jump(NativeForm::Kind kind) {
    return kind == NativeForm::Kind::JumpTo || kind == NativeForm::Kind::JumpLiteral;
}

// The cost model takes all of the plain memory for RAM, and the cache can hold all or none of it.
bool costs_as_ram(const PlainMemory& memory, const CostModel& model) {
    const uint32_t last = memory.base + (memory.size - 1);
    return model.only_ram(memory.base, last) && (!model.mode().enabled || model.ram_cacheable(memory.base, last) >= 0);
}
bool is_cached(const PlainMemory& memory, const CostModel& model) {
    return model.mode().enabled && model.ram_cacheable(memory.base, memory.base + (memory.size - 1)) == 1;
}

// A literal whose cost depends on more than the cache: in the peripherals on the phase of their bus, and uncached in
// the flash on its line buffer.
bool literal_needs_model(uint32_t address, const CostModel& model) {
    return model.memory_class(address) == (model.mode().code_cached ? MemoryClass::Peripheral : MemoryClass::Flash);
}

// An lrw after a read of a peripheral pays for it (CostConfig::lrw_after_periph_read_ws). Whether this one can be:
// it starts the block, or the instruction before it may have read one.
bool may_follow_peripheral_read(const BlockSource& source, uint32_t index) {
    const CostModel& model = *source.cost_model;
    if (!model.mode().code_cached || model.cfg.lrw_after_periph_read_ws == 0) {
        return false;
    }
    if (index == 0) {
        return true;
    }
    const SourceInstruction& before = source.instructions[index - 1];
    if (before.insn.op == Op::Lrw) {
        return before.literal == nullptr || literal_needs_model(before.insn.imm, model);
    }
    return before.insn.op == Op::Ldq || (before.form.kind == NativeForm::Kind::Access && !before.form.access.store);
}

// CostModel::interlock_ws of an access to the plain memory with the code uncached, if it does not start a sequence.
uint32_t interlock_ws(const SourceInstruction& instruction, uint32_t pc, const CostModel& model) {
    const MemoryAccess& access = instruction.form.access;
    if (instruction.form.kind != NativeForm::Kind::Access || access.word_count != 0 ||
        !model.interlock_at(model.mode(), pc) || model.code_alu_dest == nullptr ||
        model.code_alu_dest(model.code_context, pc - kInstructionSize) != instruction.insn.y) {
        return 0;
    }
    return access.store ? model.cfg.interlock_store_ws : model.cfg.interlock_load_ws;
}

}  // namespace

std::unique_ptr<Translator> Translator::make(size_t code_bytes, const InstructionHelpers& helpers) {
    std::unique_ptr<BlockAssembler> assembler = make_block_assembler();
    if (assembler == nullptr) {
        return nullptr;
    }
    return std::unique_ptr<Translator>(new Translator(code_bytes, helpers, std::move(assembler)));
}

Translator::Translator(size_t code_bytes, const InstructionHelpers& helpers, std::unique_ptr<BlockAssembler> assembler)
    : memory_(code_bytes),
      links_(memory_.capacity_bytes() / kCodeBytesPerLink),
      helpers_(helpers),
      assembler_(std::move(assembler)) {
    assembler_->install_shared_code(memory_);
    trampoline_ = assembler_->trampoline();
}

void Translator::reset() {
    memory_.reset();
    links_.reset();
    filled_.clear();
    assembler_->install_shared_code(memory_);
    trampoline_ = assembler_->trampoline();
}

// ---------------------------------------------------------------------- links

NativeBlock Translator::chain_entry(NativeBlock block) const {
    return reinterpret_cast<NativeBlock>(reinterpret_cast<uintptr_t>(block) + assembler_->chain_entry_offset());
}

NativeBlock Translator::block_of_chain_entry(NativeBlock entry) const {
    return reinterpret_cast<NativeBlock>(reinterpret_cast<uintptr_t>(entry) - assembler_->chain_entry_offset());
}

void Translator::fill_link(ChainLink& link, NativeBlock block, uint64_t required_cycles) {
    link.entry = chain_entry(block);
    link.required_cycles = required_cycles;
    assembler_->patch_link(memory_, link, link.entry);
    if (link.listed_as_filled == 0) {
        link.listed_as_filled = 1;
        filled_.push_back(&link);
    }
}

void Translator::unfill_links() {
    if (filled_.empty()) {
        return;
    }
    const CodeMemory::PatchScope patching = memory_.begin_patching();
    for (ChainLink* const link : filled_) {
        link->entry = assembler_->unchained_entry();
        link->listed_as_filled = 0;
        assembler_->reset_link(memory_, *link);
    }
    filled_.clear();
}

// ---------------------------------------------------------------------- translation

bool Translator::is_native(const BlockSource& source, uint32_t index) const {
    const SourceInstruction& instruction = source.instructions[index];
    const CostModel& model = *source.cost_model;
    const uint32_t pc = source.start_pc + index * kInstructionSize;
    switch (instruction.form.kind) {
        case NativeForm::Kind::None: return false;
        case NativeForm::Kind::Values:
        case NativeForm::Kind::Branch:
        case NativeForm::Kind::Jump:
        case NativeForm::Kind::JumpTo:
        case NativeForm::Kind::ReadControl:
        case NativeForm::Kind::WriteControl: return true;
        case NativeForm::Kind::Access:
            return source.plain_memory != nullptr && !instruction.off_plain_memory &&
                   costs_as_ram(*source.plain_memory, model) &&
                   source.plain_memory->size >= instruction.form.access.word_count * 4;
        case NativeForm::Kind::Literal:
            // (uncached from the flash, the model says what it takes: InstructionCharge::uncached_literal)
            return instruction.literal != nullptr &&
                   (!literal_needs_model(instruction.form.target, model) ||
                    (!model.mode().code_cached && pc < 1u << CostModel::kLiteralRegisterShift));
        case NativeForm::Kind::JumpLiteral:
            return instruction.literal != nullptr && !literal_needs_model(instruction.form.target, model);
    }
    return false;
}

void Translator::emit(const SourceInstruction& instruction, uint32_t pc, const HelperCall& helper) {
    const NativeForm& form = instruction.form;
    const std::optional<uint32_t> return_address =
        form.links ? std::optional(pc + kInstructionSize) : std::nullopt;
    switch (form.kind) {
        case NativeForm::Kind::None: return;
        case NativeForm::Kind::Values: form.emit(*assembler_); return;
        case NativeForm::Kind::Access: {
            MemoryAccess access = form.access;
            access.helper = helper;
            assembler_->plain_memory_access(access);
            return;
        }
        case NativeForm::Kind::Literal: assembler_->load_literal(form.rx, instruction.literal); return;
        case NativeForm::Kind::Branch: assembler_->branch(form.if_set, form.target); return;
        case NativeForm::Kind::Jump:
            if (return_address) {
                assembler_->move_constant(kLinkRegister, *return_address);
            }
            assembler_->jump(form.target);
            return;
        case NativeForm::Kind::JumpTo:
            assembler_->dynamic_jump({.target_register = form.rx, .return_address = return_address});
            return;
        case NativeForm::Kind::JumpLiteral:
            assembler_->dynamic_jump({.target_literal = instruction.literal,
                                      .expected_target = load_be32(instruction.literal),
                                      .return_address = return_address});
            return;
        case NativeForm::Kind::ReadControl:
            assembler_->read_control_register({.rx = form.rx, .number = form.control, .helper = helper});
            return;
        case NativeForm::Kind::WriteControl:
            assembler_->write_control_register({.rx = form.rx, .number = form.control, .helper = helper});
            return;
    }
}

std::expected<NativeBlock, AllocationError> Translator::translate(const BlockSource& source) {
    const CostModel& model = *source.cost_model;
    const CacheMode mode = model.mode();
    const auto count = uint32_t(source.instructions.size());
    assembler_->begin_block({.start_pc = source.start_pc,
                             .instruction_count = count,
                             .plain_memory = source.plain_memory,
                             .chain_links = &links_,
                             .cost_model = source.cost_model,
                             .cache_mode = mode});

    CostAnalysis costs(model, source.plain_memory != nullptr && costs_as_ram(*source.plain_memory, model) &&
                                  is_cached(*source.plain_memory, model));
    uint32_t native_count = 0;
    bool has_left = false;
    for (uint32_t index = 0; index < count; index++) {
        const SourceInstruction& instruction = source.instructions[index];
        const Op op = instruction.insn.op;
        const uint32_t pc = source.start_pc + index * kInstructionSize;
        const HelperCall helper{.function = helpers_[size_t(op)],
                                .insn_bits = std::bit_cast<uint64_t>(instruction.insn)};

        if (!is_native(source, index)) {
            assembler_->begin_instruction(index, InstructionForm::Helper,
                                          costs.charge(instruction.insn, pc, InstructionForm::Helper));
            assembler_->run_instruction_helper(helper);
            continue;
        }
        native_count++;

        InstructionCharge charge = costs.charge(instruction.insn, pc, InstructionForm::Native);
        const uint32_t interlock = interlock_ws(instruction, pc, model);
        if (index > 0) {
            charge.static_part.cycles += interlock;
        }
        // (the charge is for one that follows no such read)
        if (op == Op::Lrw && may_follow_peripheral_read(source, index)) {
            charge.guard =
                CostWordGuard{.offset = offsetof(CostState, bus_phase), .value = 1, .helper = helper};
        }
        assembler_->begin_instruction(index, InstructionForm::Native, charge);

        // Uncached, a literal read before a change of flow may have the fetch read again (CostModel::flow_after_read).
        // That one may have been in another block.
        if (!mode.code_cached && CostModel::changes_flow(op)) {
            assembler_->helper_when_cost_word_equals({.offset = offsetof(CostState, flash_read_next),
                                                      .value = pc | CostModel::kRereadBit,
                                                      .helper = helper});
        }

        const NativeForm::Kind kind = instruction.form.kind;
        const bool charges_itself = kind == NativeForm::Kind::Access || is_dynamic_jump(kind) ||
                                    kind == NativeForm::Kind::ReadControl || kind == NativeForm::Kind::WriteControl;
        if (!charges_itself) {
            assembler_->charge_dynamic_cost();
        }
        emit(instruction, pc, helper);
        if (index == 0 && interlock != 0) {
            assembler_->charge_when_seq_not_zero(interlock);
        }
        has_left = kind == NativeForm::Kind::Jump || is_dynamic_jump(kind);
    }
    if (!has_left) {
        assembler_->commit_history(costs.take_commit());
        assembler_->end_block();
    }

    const std::expected<NativeBlock, AllocationError> block = assembler_->finish(memory_);
    if (block) {
        totals_.native_instructions += native_count;
        totals_.helper_instructions += count - native_count;
    }
    return block;
}

}  // namespace sim::mcore::jit
