// The AArch64 BlockAssembler (AAPCS64; x18 is the platform's on macOS and is left alone).
//
// The registers:
//   x19              the BlockContext
//   x20              the CpuState
//   x21              BlockContext::limit
//   x22              the CostState
//   x28              CpuState::cycles
//   kGuest           all of the guest's registers, and C, for the whole run
//   x0 to x3, x16,   scratch; w0 a helper's result and the block's
//   x17
//
// A plain access keeps its address in w0 to the end, and has its offset in the plain memory in w16; what it costs uses
// x3 and x17, and x1 and x2 for the cache, and leaves w0 alone. Before the access it leaves w16 alone too.
//
// Blocks run in one frame, which a trampoline at the start of the code memory makes: it saves the callee's registers
// and loads the guest's. A block branches to the shared epilogue to go back, or into the next block.
//
// The code is the main path, then the exits it branches to, the calls of the model for what it finds missing in the
// cache, and the block's longer constants.
#if defined(__aarch64__)

#include <asmjit/a64.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "jit/asmjit_support.h"

namespace sim::mcore::jit {

namespace {

using namespace asmjit::a64;

constexpr Gp kContext = x19;
constexpr Gp kState = x20;
constexpr Gp kLimit = x21;
constexpr Gp kCostBase = x22;
constexpr Gp kCycles = x28;
constexpr Gp kResult = w0;

constexpr Gp kAccessAddress = w0;
constexpr Gp kCostValue = x3;
constexpr Gp kCostOther = x17;

// By slot. (The first twelve are the caller's to save, the others the callee's.)
constexpr std::array<Gp, kSlotCount> kGuest = {
    x4,  x5,  x6,  x7,  x8,   x9,  x10, x11,  // r0 to r7
    x12, x13, x14, x15, x23, x24, x25, x26,  // r8 to r15
    x27,                                      // C
};

constexpr std::array<Gp, 10> kCalleeSaved = {x19, x20, x21, x22, x23, x24, x25, x26, x27, x28};
constexpr int32_t kRegisterBytes = 8;
constexpr int32_t kFrameRecordBytes = 16;  // x29, x30
constexpr int32_t kFrameBytes = kFrameRecordBytes + int32_t(kCalleeSaved.size()) * kRegisterBytes;
static_assert(kFrameBytes % 16 == 0);

constexpr uint32_t kJumpEntryShift = std::countr_zero(sizeof(JumpTableEntry));

template <typename T>
uint64_t address_of(T* pointer) {
    return reinterpret_cast<uint64_t>(pointer);
}

Gp slot(uint32_t number) {
    return kGuest[number].w();
}
Mem slot_home(uint32_t number) {
    const size_t offset = number == kConditionSlot ? offsetof(CpuState, c) : offsetof(CpuState, r) + number * 4;
    return ptr(kState, int32_t(offset));
}
Mem control_home(uint32_t number) {
    return ptr(kState, int32_t(offsetof(CpuState, cr) + number * 4));
}
Mem context_field(size_t offset) {
    return ptr(kContext, int32_t(offset));
}
Mem cost_field(int32_t offset) {
    return ptr(kCostBase, offset);
}

// What add, sub and cmp take as an immediate: twelve bits, or twelve bits shifted by twelve. (asmjit chooses.)
constexpr bool is_arithmetic_immediate(uint32_t value) {
    return value <= 0xFFF || (value & ~0xFFF000u) == 0;
}
bool is_logical_immediate(uint32_t value) {
    return asmjit::arm::Utils::is_logical_imm(value, 32);
}

// The model's functions that native code calls. A data access's come first, each again kDataCalls later as the form for
// code that has stored CostState::since_access itself.
constexpr size_t kDataCalls = 4;
constexpr std::array<ModelCall, 14> kModelCalls = {&call_with_since<&CostModel::jit_data>,
                                                   &call_with_since<&CostModel::jit_cacheable_load>,
                                                   &call_with_since<&CostModel::jit_cacheable_load, true>,
                                                   &call_with_since<&CostModel::jit_register_list>,
                                                   &call_without_history<&CostModel::jit_data>,
                                                   &call_without_history<&CostModel::jit_cacheable_load>,
                                                   &call_literal_miss<&CostModel::jit_cacheable_load>,
                                                   &call_without_history<&CostModel::jit_register_list>,
                                                   &call_fetch_miss,
                                                   &call_fetch_line,
                                                   &call_prefetch,
                                                   &call_jump,
                                                   &call_without_history<&CostModel::jit_earn_overlap>,
                                                   &call_without_history<&CostModel::jit_uncached_literal>};

// Of the guest's registers, those that a call of the model does not keep: of x4 to x15, which are kGuest's first.
constexpr uint32_t kCallerSavedGuest = kModelCallKeepsX9ToX15 ? 5 : 12;
static_assert(kGuest[0].id() == 4 && kGuest[4].id() == 8 && kGuest[11].id() == 15);

// A word's address: a register plus `constant`, or `constant` alone.
struct GuestAddress {
    std::optional<Gp> base{};
    uint32_t constant = 0;
};

class Aarch64BlockAssembler final : public HostBlockAssembler {
   public:
    void install_shared_code(CodeMemory& memory) override;
    Trampoline trampoline() const override { return trampoline_; }
    uint32_t chain_entry_offset() const override { return 0; }
    NativeBlock unchained_entry() const override { return reinterpret_cast<NativeBlock>(shared_unchained_); }
    void patch_link(CodeMemory& memory, const ChainLink& link, NativeBlock entry) override;
    void reset_link(CodeMemory& memory, const ChainLink& link) override;

    void begin_block(const BlockPlan& plan) override;
    void begin_instruction(uint32_t index, InstructionForm form, const InstructionCharge& charge) override;
    void commit_history(const HistoryCommit& commit) override { pending_history_.merge(commit); }
    void charge_dynamic_cost() override;
    void helper_when_cost_word_equals(const CostWordGuard& guard) override;
    void charge_when_seq_not_zero(uint32_t cycles) override;

    void alu_register(AluOperation operation, uint32_t rx, uint32_t ry) override;
    void alu_immediate(AluOperation operation, uint32_t rx, uint32_t immediate) override;
    void unary(UnaryOperation operation, uint32_t rx) override;
    void shift_immediate(ShiftOperation operation, uint32_t rx, uint32_t count) override;
    void shift_by_register(ShiftOperation operation, uint32_t rx, uint32_t ry) override;
    void shift_through_carry(CarryShiftOperation operation, uint32_t rx) override;
    void carry_arithmetic(CarryArithmetic operation, uint32_t rx, uint32_t ry) override;
    void compare_registers(Comparison comparison, uint32_t rx, uint32_t ry) override;
    void compare_immediate(Comparison comparison, uint32_t rx, uint32_t immediate) override;
    void test_no_zero_byte(uint32_t rx) override;
    void decrement_and_test(DecrementTest test, uint32_t rx) override;
    void conditional_update(ConditionalUpdate update, uint32_t rx, uint32_t ry) override;
    void move_condition(uint32_t rx, bool inverted) override;
    void move_register(uint32_t rx, uint32_t ry) override { assembler_.mov(slot(rx), slot(ry)); }
    void move_constant(uint32_t rx, uint32_t value) override { load_constant(slot(rx), value); }
    void generate_bit_from_register(uint32_t rx, uint32_t ry) override;
    void extract_byte(uint32_t ry, uint32_t byte_index) override;
    void load_literal(uint32_t rx, const uint8_t* literal) override;
    void plain_memory_access(const MemoryAccess& access) override;
    void read_control_register(const ControlRegisterMove& move) override;
    void write_control_register(const ControlRegisterMove& move) override;

    void branch(bool if_set, uint32_t target) override;
    void jump(uint32_t target) override;
    void dynamic_jump(const DynamicJump& jump) override;
    void run_instruction_helper(const HelperCall& helper) override;
    void end_block() override { leave_for(progress_.end_pc()); }
    std::expected<NativeBlock, AllocationError> finish(CodeMemory& memory) override;

   private:
    // ---------------------------------------------------------------------- the frame and the shared code
    void restart_code();
    void move_guest_registers(bool to_state);
    void move_model_call_registers(bool save);

    // ---------------------------------------------------------------------- constants
    void load_constant(const Gp& destination, uint64_t value);
    asmjit::Label pooled(uint64_t value);
    // (w17 has one that is no immediate)
    void subtract_constant(const Gp& result, const Gp& value, uint32_t constant);
    void compare_constant(const Gp& value, uint32_t constant);

    // ---------------------------------------------------------------------- what it costs
    void advance_cycles(int64_t amount);
    void apply_cost_update(const CostUpdate& update) override;
    void add_to_cost_field(int32_t offset, uint64_t amount);
    void store_cost_word(uint32_t value, int32_t offset);
    void check_page_buffer(const PageBufferCheck& check);
    void emit_page_buffer_miss(const PendingExit& miss) override;
    void emit_fetch_miss_wait(const PageBufferCheck& check);
    void charge_multiplier(const MultiplierCycles& multiplier);

    // The parts of a pending history.
    static constexpr uint8_t kSeq = 1;
    static constexpr uint8_t kPair = 2;
    static constexpr uint8_t kSince = 4;
    static constexpr uint8_t kRest = 8;
    static constexpr uint8_t kAll = kSeq | kPair | kSince | kRest;
    void store_history(const PendingHistory& history, uint8_t parts);
    void store_pending_history(uint8_t parts);  // and they are no longer pending
    void store_history_before_leaving() override { store_pending_history(kAll); }
    void emit_exit_history(const PendingExit& exit) override;
    void reset_history_if_taken();
    void store_reset_history(bool accessed_data, bool keep_loop_line);
    void charge_by_seq(const SeqTable& table);
    void charge_dynamic_pair(bool literal);
    void charge_access_pair();
    void since_after_in_cost_value(uint32_t increments);

    // A call of the model, which keeps the guest's registers. Those of a miss come after the block's exits.
    struct CostCall {
        asmjit::Label entry{};
        asmjit::Label resume{};
        ModelCall function = nullptr;
        GuestAddress address{};
        uint32_t argument = 0;
        PendingHistory history{};
    };
    asmjit::Label add_cost_call(ModelCall function, const GuestAddress& address, uint32_t argument,
                                const asmjit::Label& resume);
    void emit_cost_call(const CostCall& call);
    void call_uncached_literal(const UncachedLiteral& literal);
    void test_instruction_ways(const uint8_t* presence);
    void check_fetch_line(const FetchLineCheck& check);
    void check_prefetch(const PrefetchCheck& check);
    void check_cached_literal(uint32_t address, const uint8_t* presence);
    void check_cached_access(uint32_t words);
    void check_cached_list(uint32_t words, const asmjit::Label& call);
    void charge_store_after_fill(const GuestAddress& last_word);
    void store_access_kind(const GuestAddress& address, uint32_t other_kind);

    // ---------------------------------------------------------------------- memory
    void plain_register_list(const MemoryAccess& access);
    // The labels: of the fallback, and of the main path after the access.
    std::pair<asmjit::Label, asmjit::Label> add_memory_fallback(const MemoryAccess& access);
    void leave_if_store_barrier(const asmjit::Label& fallback);
    void load_bytes(const Gp& destination, const Mem& bytes, uint32_t size);
    void emit_memory_fallback(const PendingExit& fallback) override;
    bool tries_cached_rom(const PendingExit& fallback) const;
    void emit_cached_rom_load(const PendingExit& fallback, const asmjit::Label& helper_path);

    // ---------------------------------------------------------------------- helpers and exits
    void call_instruction_helper(const HelperCall& helper, uint32_t pc);
    void leave_to_helper_if_user(const HelperCall& helper);
    void emit_helper_instead(const PendingExit& exit) override;
    void leave_through_link(uint32_t target_pc, ChainLink* link) override;

    asmjit::Label new_label() override { return assembler_.new_label(); }
    void bind(const asmjit::Label& label) override { assembler_.bind(label); }
    // The guest's registers stay in the host's.
    uint32_t note_exit_host_state() override { return 0; }
    void write_back_for_exit(const PendingExit&) override {}
    void write_back_before_leaving() override {}

    asmjit::CodeHolder code_;
    Assembler assembler_;
    RecordingErrorHandler errors_;

    Trampoline trampoline_ = nullptr;
    uint64_t shared_epilogue_ = 0;
    uint64_t shared_dispatch_ = 0;
    uint64_t shared_unchained_ = 0;
    uint64_t shared_store_guest_ = 0;
    uint64_t shared_load_guest_ = 0;
    std::array<uint64_t, kModelCalls.size()> shared_model_calls_{};

    // The block's branches to the shared code, which a conditional one may not reach.
    asmjit::Label epilogue_;
    asmjit::Label unchained_;
    std::vector<CostCall> cost_calls_;

    // The block's 64-bit constants that take more than two instructions, each once.
    std::vector<std::pair<uint64_t, asmjit::Label>> pool_;
    bool pool_open_ = false;

    struct LinkSite {
        ChainLink* link = nullptr;
        asmjit::Label branch;
    };
    std::vector<LinkSite> link_sites_;
};

// ---------------------------------------------------------------------- the frame and the shared code

void Aarch64BlockAssembler::restart_code() {
    code_.reset();
    errors_.clear();
    require_ok(code_.init(asmjit::Environment::host()), "asmjit init");
    // (init() leaves .text the virtual size of the largest block so far, and each would reserve that)
    code_.text_section()->set_virtual_size(0);
    code_.set_error_handler(&errors_);
    require_ok(code_.attach(&assembler_), "asmjit attach");
}

void Aarch64BlockAssembler::install_shared_code(CodeMemory& memory) {
    pool_open_ = false;
    restart_code();

    // The trampoline: x0 the context, x1 the block.
    const auto move_callee_saved = [&](bool save) {
        for (size_t at = 0; at < kCalleeSaved.size(); at += 2) {
            const Mem home = ptr(sp, kFrameRecordBytes + int32_t(at) * kRegisterBytes);
            if (save) {
                assembler_.stp(kCalleeSaved[at], kCalleeSaved[at + 1], home);
            } else {
                assembler_.ldp(kCalleeSaved[at], kCalleeSaved[at + 1], home);
            }
        }
    };
    assembler_.stp(x29, x30, ptr_pre(sp, -kFrameBytes));
    assembler_.mov(x29, sp);
    move_callee_saved(true);
    assembler_.mov(kContext, x0);
    assembler_.ldr(kState, context_field(offsetof(BlockContext, state)));
    assembler_.ldr(kCostBase, context_field(offsetof(BlockContext, cost_state)));
    assembler_.ldr(kLimit, context_field(offsetof(BlockContext, limit)));
    move_guest_registers(false);
    assembler_.br(x1);

    const asmjit::Label epilogue = assembler_.new_label();
    assembler_.bind(epilogue);
    move_guest_registers(true);
    move_callee_saved(false);
    assembler_.ldp(x29, x30, ptr_post(sp, kFrameBytes));
    assembler_.ret(x30);

    // Called with a dynamic jump's target in w0: x16 gets the entry of its block, or 0, and then w0 Outcome::Jumped.
    // (The branch itself is at each site, for the host's prediction. An odd target is never in the table.)
    const asmjit::Label dispatch = assembler_.new_label();
    const asmjit::Label miss = assembler_.new_label();
    assembler_.bind(dispatch);
    assembler_.tbnz(w0, asmjit::imm(0), miss);
    assembler_.ldr(x1, context_field(offsetof(BlockContext, jump_table)));
    assembler_.ubfx(w2, w0, asmjit::imm(1), asmjit::imm(std::countr_zero(kJumpTableEntries)));
    assembler_.add(x1, x1, x2, lsl(kJumpEntryShift));
    assembler_.ldr(w2, ptr(x1, offsetof(JumpTableEntry, pc)));
    assembler_.cmp(w2, w0);
    assembler_.b_ne(miss);
    assembler_.ldr(x3, ptr(x1, offsetof(JumpTableEntry, required_cycles)));
    assembler_.add(x2, kCycles, x3);
    assembler_.cmp(x2, kLimit);
    assembler_.b_hi(miss);
    assembler_.ldr(x16, ptr(x1, offsetof(JumpTableEntry, entry)));
    assembler_.ret(x30);
    assembler_.bind(miss);
    assembler_.mov(x16, xzr);
    load_constant(kResult, uint32_t(Outcome::Jumped));
    assembler_.ret(x30);

    // An exit that does not chain, with its link in x1.
    const asmjit::Label unchained = assembler_.new_label();
    assembler_.bind(unchained);
    assembler_.str(x1, context_field(offsetof(BlockContext, unfilled_link)));
    assembler_.ldr(w16, ptr(x1, offsetof(ChainLink, target_pc)));
    assembler_.str(w16, context_field(offsetof(BlockContext, next_pc)));
    load_constant(kResult, uint32_t(Outcome::Jumped));
    assembler_.b(epilogue);

    // Around a helper. (The scratch registers stay.)
    const asmjit::Label store_guest = assembler_.new_label();
    const asmjit::Label load_guest = assembler_.new_label();
    assembler_.bind(store_guest);
    move_guest_registers(true);
    assembler_.ret(x30);
    assembler_.bind(load_guest);
    move_guest_registers(false);
    assembler_.ret(x30);

    // The calls of the model, with the arguments where it takes them.
    constexpr int32_t kCallFrameBytes = kFrameRecordBytes + int32_t(kCallerSavedGuest + 1) / 2 * 2 * kRegisterBytes;
    std::array<asmjit::Label, kModelCalls.size()> model_calls;
    for (size_t call = 0; call < kModelCalls.size(); call++) {
        model_calls[call] = assembler_.new_label();
        assembler_.bind(model_calls[call]);
        assembler_.stp(x29, x30, ptr_pre(sp, -kCallFrameBytes));
        move_model_call_registers(true);
        load_constant(x16, address_of(kModelCalls[call]));
        assembler_.blr(x16);
        move_model_call_registers(false);
        assembler_.ldp(x29, x30, ptr_post(sp, kCallFrameBytes));
        assembler_.ret(x30);
    }

    errors_.throw_if_failed("AArch64 shared code");
    const auto installed = install_code(code_, memory);
    if (!installed) {
        throw JitError("no code memory for the AArch64 shared code");
    }
    const uint64_t base = reinterpret_cast<uint64_t>(*installed);
    const auto address = [&](const asmjit::Label& label) { return base + code_.label_offset(label.id()); };
    trampoline_ = reinterpret_cast<Trampoline>(base);
    shared_epilogue_ = address(epilogue);
    shared_dispatch_ = address(dispatch);
    shared_unchained_ = address(unchained);
    shared_store_guest_ = address(store_guest);
    shared_load_guest_ = address(load_guest);
    std::ranges::transform(model_calls, shared_model_calls_.begin(), address);
}

void Aarch64BlockAssembler::move_guest_registers(bool to_state) {
    const Mem cycles = ptr(kState, offsetof(CpuState, cycles));
    for (uint32_t number = 0; number < kRegisters; number += 2) {
        if (to_state) {
            assembler_.stp(slot(number), slot(number + 1), slot_home(number));
        } else {
            assembler_.ldp(slot(number), slot(number + 1), slot_home(number));
        }
    }
    if (to_state) {
        assembler_.str(slot(kConditionSlot), slot_home(kConditionSlot));
        assembler_.str(kCycles, cycles);
    } else {
        assembler_.ldr(slot(kConditionSlot), slot_home(kConditionSlot));
        assembler_.ldr(kCycles, cycles);
    }
}

void Aarch64BlockAssembler::move_model_call_registers(bool save) {
    for (uint32_t at = 0; at < kCallerSavedGuest; at += 2) {
        const Mem home = ptr(sp, kFrameRecordBytes + int32_t(at) * kRegisterBytes);
        const bool pair = at + 1 < kCallerSavedGuest;
        if (pair && save) {
            assembler_.stp(kGuest[at], kGuest[at + 1], home);
        } else if (pair) {
            assembler_.ldp(kGuest[at], kGuest[at + 1], home);
        } else if (save) {
            assembler_.str(kGuest[at], home);
        } else {
            assembler_.ldr(kGuest[at], home);
        }
    }
}

namespace {

// `site` is a b, which reaches 128 MB either way: further than the code memory is large.
void patch_branch(CodeMemory& memory, uint32_t* site, const void* target) {
    constexpr uint32_t kBranch = 0x1400'0000;
    constexpr uint32_t kOffsetMask = 0x03FF'FFFF;  // in words
    const int64_t distance = reinterpret_cast<int64_t>(target) - reinterpret_cast<int64_t>(site);
    memory.patch_word(site, kBranch | (uint32_t(distance / 4) & kOffsetMask));
}

}  // namespace

void Aarch64BlockAssembler::patch_link(CodeMemory& memory, const ChainLink& link, NativeBlock entry) {
    if (link.patch_site != nullptr) {
        patch_branch(memory, link.patch_site, reinterpret_cast<const void*>(entry));
    }
}

void Aarch64BlockAssembler::reset_link(CodeMemory& memory, const ChainLink& link) {
    if (link.patch_site != nullptr) {
        patch_branch(memory, link.patch_site, link.unfilled_site);
    }
}

// ---------------------------------------------------------------------- constants

void Aarch64BlockAssembler::load_constant(const Gp& destination, uint64_t value) {
    const auto halfword = [value](uint32_t index) { return uint32_t(value >> (16 * index) & 0xFFFF); };
    const uint32_t halfwords = destination.is_gp32() ? 2 : 4;
    uint32_t more = 0;
    for (uint32_t index = 1; index < halfwords; index++) {
        more += halfword(index) != 0 ? 1u : 0u;
    }
    if (more >= 2 && pool_open_) {
        assembler_.ldr(destination, ptr(pooled(value)));
        return;
    }
    assembler_.movz(destination, asmjit::imm(halfword(0)));
    for (uint32_t index = 1; index < halfwords; index++) {
        if (halfword(index) != 0) {
            assembler_.movk(destination, asmjit::imm(halfword(index)), lsl(16 * index));
        }
    }
}

asmjit::Label Aarch64BlockAssembler::pooled(uint64_t value) {
    const auto known = std::ranges::find(pool_, value, &std::pair<uint64_t, asmjit::Label>::first);
    if (known != pool_.end()) {
        return known->second;
    }
    return pool_.emplace_back(value, assembler_.new_label()).second;
}

void Aarch64BlockAssembler::subtract_constant(const Gp& result, const Gp& value, uint32_t constant) {
    if (is_arithmetic_immediate(constant)) {
        assembler_.sub(result, value, asmjit::imm(constant));
        return;
    }
    load_constant(w17, constant);
    assembler_.sub(result, value, w17);
}

void Aarch64BlockAssembler::compare_constant(const Gp& value, uint32_t constant) {
    if (is_arithmetic_immediate(constant)) {
        assembler_.cmp(value, asmjit::imm(constant));
        return;
    }
    load_constant(w17, constant);
    assembler_.cmp(value, w17);
}

// ---------------------------------------------------------------------- operations

void Aarch64BlockAssembler::alu_register(AluOperation operation, uint32_t rx, uint32_t ry) {
    const Gp source = slot(ry);
    const Gp target = slot(rx);
    switch (operation) {
        case AluOperation::Add: assembler_.add(target, target, source); return;
        case AluOperation::Subtract: assembler_.sub(target, target, source); return;
        case AluOperation::ReverseSubtract: assembler_.sub(target, source, target); return;
        case AluOperation::And: assembler_.and_(target, target, source); return;
        case AluOperation::AndNot: assembler_.bic(target, target, source); return;
        case AluOperation::Or: assembler_.orr(target, target, source); return;
        case AluOperation::Xor: assembler_.eor(target, target, source); return;
        case AluOperation::Multiply: assembler_.mul(target, target, source); return;
        case AluOperation::MultiplySignedHalfwords:
            assembler_.sxth(w16, target);
            assembler_.sxth(w17, source);
            assembler_.mul(target, w16, w17);
            return;
        case AluOperation::AddHalfwordIndex: assembler_.add(target, target, source, lsl(1)); return;
        case AluOperation::AddWordIndex: assembler_.add(target, target, source, lsl(2)); return;
    }
}

void Aarch64BlockAssembler::alu_immediate(AluOperation operation, uint32_t rx, uint32_t immediate) {
    const Gp target = slot(rx);
    const bool logical = operation == AluOperation::And || operation == AluOperation::Or;
    const bool encodes = operation != AluOperation::ReverseSubtract &&
                         (logical ? is_logical_immediate(immediate) : is_arithmetic_immediate(immediate));
    asmjit::Operand source = asmjit::imm(immediate);
    if (!encodes) {
        load_constant(w16, immediate);
        source = w16;
    }
    asmjit::InstId instruction = Inst::kIdNone;
    switch (operation) {
        case AluOperation::Add: instruction = Inst::kIdAdd; break;
        case AluOperation::Subtract: instruction = Inst::kIdSub; break;
        case AluOperation::And: instruction = Inst::kIdAnd; break;
        case AluOperation::Or: instruction = Inst::kIdOrr; break;
        case AluOperation::ReverseSubtract: assembler_.sub(target, w16, target); return;
        case AluOperation::AndNot:
        case AluOperation::Xor:
        case AluOperation::Multiply:
        case AluOperation::MultiplySignedHalfwords:
        case AluOperation::AddHalfwordIndex:
        case AluOperation::AddWordIndex: throw JitError("no immediate form of this ALU operation");
    }
    assembler_.emit(instruction, target, target, source);
}

void Aarch64BlockAssembler::unary(UnaryOperation operation, uint32_t rx) {
    const Gp target = slot(rx);
    switch (operation) {
        case UnaryOperation::Complement: assembler_.mvn(target, target); return;
        case UnaryOperation::AbsoluteValue:
            // (0x80000000 stays)
            assembler_.cmp(target, asmjit::imm(0));
            assembler_.cneg(target, target, CondCode::kLT);
            return;
        case UnaryOperation::ZeroExtendByte: assembler_.uxtb(target, target); return;
        case UnaryOperation::ZeroExtendHalfword: assembler_.uxth(target, target); return;
        case UnaryOperation::SignExtendByte: assembler_.sxtb(target, target); return;
        case UnaryOperation::SignExtendHalfword: assembler_.sxth(target, target); return;
        case UnaryOperation::LeadingZeros: assembler_.clz(target, target); return;  // (32 of 0, as ff1)
    }
}

void Aarch64BlockAssembler::shift_immediate(ShiftOperation operation, uint32_t rx, uint32_t count) {
    const Gp target = slot(rx);
    switch (operation) {
        case ShiftOperation::Left: assembler_.lsl(target, target, asmjit::imm(count)); return;
        case ShiftOperation::RightLogical: assembler_.lsr(target, target, asmjit::imm(count)); return;
        case ShiftOperation::RightArithmetic: assembler_.asr(target, target, asmjit::imm(count)); return;
        case ShiftOperation::RotateLeft: assembler_.ror(target, target, asmjit::imm(32 - count)); return;
    }
}

// (the host takes the count modulo 32, and the guest's 32 to 63 shift everything out)
void Aarch64BlockAssembler::shift_by_register(ShiftOperation operation, uint32_t rx, uint32_t ry) {
    const Gp target = slot(rx);
    assembler_.and_(w16, slot(ry), asmjit::imm(63));
    switch (operation) {
        case ShiftOperation::Left:
            assembler_.lsl(w17, target, w16);
            assembler_.cmp(w16, asmjit::imm(31));
            assembler_.csel(target, w17, wzr, CondCode::kLS);
            return;
        case ShiftOperation::RightLogical:
            assembler_.lsr(w17, target, w16);
            assembler_.cmp(w16, asmjit::imm(31));
            assembler_.csel(target, w17, wzr, CondCode::kLS);
            return;
        case ShiftOperation::RightArithmetic:
            load_constant(w17, 31);
            assembler_.cmp(w16, w17);
            assembler_.csel(w16, w16, w17, CondCode::kLS);
            assembler_.asr(target, target, w16);
            return;
        case ShiftOperation::RotateLeft: break;
    }
    throw JitError("no register form of this shift");
}

void Aarch64BlockAssembler::shift_through_carry(CarryShiftOperation operation, uint32_t rx) {
    const Gp target = slot(rx);
    const Gp condition = slot(kConditionSlot);
    switch (operation) {
        case CarryShiftOperation::LeftIntoCarry:
            assembler_.lsr(condition, target, asmjit::imm(31));
            assembler_.lsl(target, target, asmjit::imm(1));
            return;
        case CarryShiftOperation::RightLogicalIntoCarry:
            assembler_.and_(condition, target, asmjit::imm(1));
            assembler_.lsr(target, target, asmjit::imm(1));
            return;
        case CarryShiftOperation::RightArithmeticIntoCarry:
            assembler_.and_(condition, target, asmjit::imm(1));
            assembler_.asr(target, target, asmjit::imm(1));
            return;
        case CarryShiftOperation::RotateRightThroughCarry:
            assembler_.and_(w16, target, asmjit::imm(1));
            assembler_.lsr(target, target, asmjit::imm(1));
            assembler_.orr(target, target, condition, lsl(31));
            assembler_.mov(condition, w16);
            return;
    }
}

// (the host's carry is no borrow too, and comparing C with 1 puts C there)
void Aarch64BlockAssembler::carry_arithmetic(CarryArithmetic operation, uint32_t rx, uint32_t ry) {
    const Gp target = slot(rx);
    const Gp condition = slot(kConditionSlot);
    assembler_.cmp(condition, asmjit::imm(1));
    if (operation == CarryArithmetic::AddWithCarry) {
        assembler_.adcs(target, target, slot(ry));
    } else {
        assembler_.sbcs(target, target, slot(ry));
    }
    assembler_.cset(condition, CondCode::kCS);
}

void Aarch64BlockAssembler::compare_registers(Comparison comparison, uint32_t rx, uint32_t ry) {
    const Gp condition = slot(kConditionSlot);
    switch (comparison) {
        case Comparison::HigherOrSame:
            assembler_.cmp(slot(rx), slot(ry));
            assembler_.cset(condition, CondCode::kHS);
            return;
        case Comparison::LessSigned:
            assembler_.cmp(slot(rx), slot(ry));
            assembler_.cset(condition, CondCode::kLT);
            return;
        case Comparison::NotEqual:
            assembler_.cmp(slot(rx), slot(ry));
            assembler_.cset(condition, CondCode::kNE);
            return;
        case Comparison::SharesSetBit:
            assembler_.tst(slot(rx), slot(ry));
            assembler_.cset(condition, CondCode::kNE);
            return;
        case Comparison::BitSet: break;
    }
    throw JitError("no register form of this comparison");
}

void Aarch64BlockAssembler::compare_immediate(Comparison comparison, uint32_t rx, uint32_t immediate) {
    const Gp condition = slot(kConditionSlot);
    switch (comparison) {
        case Comparison::HigherOrSame:
            compare_constant(slot(rx), immediate);
            assembler_.cset(condition, CondCode::kHS);
            return;
        case Comparison::LessSigned:
            compare_constant(slot(rx), immediate);
            assembler_.cset(condition, CondCode::kLT);
            return;
        case Comparison::NotEqual:
            compare_constant(slot(rx), immediate);
            assembler_.cset(condition, CondCode::kNE);
            return;
        case Comparison::BitSet:
            assembler_.ubfx(condition, slot(rx), asmjit::imm(immediate), asmjit::imm(1));
            return;
        case Comparison::SharesSetBit: break;
    }
    throw JitError("no immediate form of this comparison");
}

// v has a zero byte exactly if (v - 0x01010101) & ~v & 0x80808080 is not 0.
void Aarch64BlockAssembler::test_no_zero_byte(uint32_t rx) {
    load_constant(w16, 0x01010101);
    assembler_.sub(w16, slot(rx), w16);
    assembler_.bic(w16, w16, slot(rx));
    assembler_.tst(w16, asmjit::imm(0x80808080u));
    assembler_.cset(slot(kConditionSlot), CondCode::kEQ);
}

// (on the result: the subtraction's own flags compare the value before with 1)
void Aarch64BlockAssembler::decrement_and_test(DecrementTest test, uint32_t rx) {
    const Gp condition = slot(kConditionSlot);
    assembler_.sub(slot(rx), slot(rx), asmjit::imm(1));
    assembler_.cmp(slot(rx), asmjit::imm(0));
    switch (test) {
        case DecrementTest::NotZero: assembler_.cset(condition, CondCode::kNE); return;
        case DecrementTest::Positive: assembler_.cset(condition, CondCode::kGT); return;
        case DecrementTest::Negative: assembler_.cset(condition, CondCode::kLT); return;
    }
}

void Aarch64BlockAssembler::conditional_update(ConditionalUpdate update, uint32_t rx, uint32_t ry) {
    const Gp target = slot(rx);
    Gp value = w16;
    CondCode when = CondCode::kNE;
    switch (update) {
        case ConditionalUpdate::MoveIfClear: when = CondCode::kEQ; [[fallthrough]];
        case ConditionalUpdate::MoveIfSet: value = slot(ry); break;
        case ConditionalUpdate::ClearIfClear: when = CondCode::kEQ; [[fallthrough]];
        case ConditionalUpdate::ClearIfSet: value = wzr; break;
        case ConditionalUpdate::IncrementIfClear: when = CondCode::kEQ; [[fallthrough]];
        case ConditionalUpdate::IncrementIfSet: assembler_.add(value, target, asmjit::imm(1)); break;
        case ConditionalUpdate::DecrementIfClear: when = CondCode::kEQ; [[fallthrough]];
        case ConditionalUpdate::DecrementIfSet: assembler_.sub(value, target, asmjit::imm(1)); break;
    }
    assembler_.cmp(slot(kConditionSlot), asmjit::imm(0));
    assembler_.csel(target, value, target, when);
}

void Aarch64BlockAssembler::move_condition(uint32_t rx, bool inverted) {
    if (inverted) {
        assembler_.eor(slot(rx), slot(kConditionSlot), asmjit::imm(1));
    } else {
        assembler_.mov(slot(rx), slot(kConditionSlot));
    }
}

void Aarch64BlockAssembler::generate_bit_from_register(uint32_t rx, uint32_t ry) {
    load_constant(w16, 1);
    assembler_.lsl(w16, w16, slot(ry));
    assembler_.tst(slot(ry), asmjit::imm(32));
    assembler_.csel(slot(rx), wzr, w16, CondCode::kNE);
}

void Aarch64BlockAssembler::extract_byte(uint32_t ry, uint32_t byte_index) {
    const Gp result = slot(kExtractedByte);
    assembler_.ubfx(result, slot(ry), asmjit::imm(8 * (3 - byte_index)), asmjit::imm(8));
    assembler_.cmp(result, asmjit::imm(0));
    assembler_.cset(slot(kConditionSlot), CondCode::kNE);
}

void Aarch64BlockAssembler::load_literal(uint32_t rx, const uint8_t* literal) {
    load_constant(x16, address_of(literal));
    load_bytes(slot(rx), ptr(x16), 4);
    charge_dynamic_pair(true);
}

// ---------------------------------------------------------------------- memory

// Every branch to the fallback comes before anything has changed, so that the helper starts the instruction afresh.
void Aarch64BlockAssembler::plain_memory_access(const MemoryAccess& access) {
    if (access.word_count != 0) {
        plain_register_list(access);
        return;
    }

    const PlainMemory& memory = *progress_.plan.plain_memory;
    const Gp data = slot(access.data_register);
    charge_dynamic_cost();
    const auto [fallback, resume] = add_memory_fallback(access);
    assembler_.add(kAccessAddress, slot(access.base_register), asmjit::imm(access.displacement));

    // Aligned and in the memory. One test does for a memory of a power of two that is aligned to its size: the bits
    // above it and those below the access are its base.
    const uint32_t outside = ~(memory.size - 1) | (access.size - 1);
    if (std::has_single_bit(memory.size) && (memory.base & (memory.size - 1)) == 0 && is_logical_immediate(outside) &&
        is_arithmetic_immediate(memory.base)) {
        assembler_.and_(w17, kAccessAddress, asmjit::imm(outside));
        compare_constant(w17, memory.base);
        assembler_.b_ne(fallback);
        subtract_constant(w16, kAccessAddress, memory.base);
    } else {
        if (access.size > 1) {
            assembler_.tst(kAccessAddress, asmjit::imm(access.size - 1));
            assembler_.b_ne(fallback);
        }
        subtract_constant(w16, kAccessAddress, memory.base);
        compare_constant(w16, memory.size);
        assembler_.b_hs(fallback);
    }

    assembler_.ldr(x2, context_field(offsetof(BlockContext, plain_pages)));
    assembler_.lsr(w17, w16, asmjit::imm(memory.page_shift));
    assembler_.ldrb(w17, ptr(x2, x17));
    assembler_.tbz(w17, asmjit::imm(std::countr_zero(access.store ? kPlainStore : kPlainLoad)), fallback);
    if (access.store) {
        leave_if_store_barrier(fallback);
    }

    assembler_.ldr(x2, context_field(offsetof(BlockContext, plain_bytes)));
    const Mem bytes = ptr(x2, x16);
    if (!access.store) {
        load_bytes(data, bytes, access.size);
    } else if (access.size == 1) {
        assembler_.strb(data, bytes);
    } else if (access.size == 2) {
        assembler_.rev16(w17, data);
        assembler_.strh(w17, bytes);
    } else {
        assembler_.rev(w17, data);
        assembler_.str(w17, bytes);
    }

    check_cached_access(0);
    charge_dynamic_pair(false);
    assembler_.bind(resume);
}

void Aarch64BlockAssembler::leave_if_store_barrier(const asmjit::Label& fallback) {
    assembler_.ldr(x2, context_field(offsetof(BlockContext, plain_store_barrier)));
    assembler_.ldrb(w17, ptr(x2));
    assembler_.cbnz(w17, fallback);
}

void Aarch64BlockAssembler::load_bytes(const Gp& destination, const Mem& bytes, uint32_t size) {
    if (size == 1) {
        assembler_.ldrb(destination, bytes);
    } else if (size == 2) {
        assembler_.ldrh(destination, bytes);
        assembler_.rev16(destination, destination);
    } else {
        assembler_.ldr(destination, bytes);
        assembler_.rev(destination, destination);
    }
}

// Native if all its words are plain. (The translator lets only a list through that fits in the plain memory.)
void Aarch64BlockAssembler::plain_register_list(const MemoryAccess& access) {
    const PlainMemory& memory = *progress_.plan.plain_memory;
    const uint32_t bytes = access.word_count * 4;
    const auto [fallback, resume] = add_memory_fallback(access);

    // (a copy, for what the cache makes of it: an ldm from r0 up loads the base too)
    assembler_.mov(kAccessAddress, slot(access.base_register));
    assembler_.tst(kAccessAddress, asmjit::imm(3));
    assembler_.b_ne(fallback);
    subtract_constant(w16, kAccessAddress, memory.base);
    compare_constant(w16, memory.size - bytes);
    assembler_.b_hi(fallback);

    // Each page it touches.
    assembler_.ldr(x2, context_field(offsetof(BlockContext, plain_pages)));
    const auto check_page_at = [&](uint32_t byte) {
        assembler_.add(w17, w16, asmjit::imm(byte));
        assembler_.lsr(w17, w17, asmjit::imm(memory.page_shift));
        assembler_.ldrb(w17, ptr(x2, x17));
        assembler_.tbz(w17, asmjit::imm(std::countr_zero(access.store ? kPlainStore : kPlainLoad)), fallback);
    };
    for (uint32_t byte = 0; byte < bytes; byte += uint32_t{1} << memory.page_shift) {
        check_page_at(byte);
    }
    check_page_at(bytes - 1);
    if (access.store) {
        leave_if_store_barrier(fallback);
    }

    charge_dynamic_cost();
    assembler_.ldr(x2, context_field(offsetof(BlockContext, plain_bytes)));
    assembler_.add(x2, x2, x16);
    for (uint32_t word = 0; word < access.word_count; word += 2) {
        const Mem at = ptr(x2, int32_t(word * 4));
        const bool pair = word + 1 < access.word_count;
        const Gp first = slot(access.data_register + word);
        const Gp second = pair ? slot(access.data_register + word + 1) : Gp();
        if (access.store) {
            assembler_.rev(w17, first);
            if (pair) {
                assembler_.rev(w1, second);
                assembler_.stp(w17, w1, at);
            } else {
                assembler_.str(w17, at);
            }
        } else {
            if (pair) {
                assembler_.ldp(first, second, at);
                assembler_.rev(second, second);
            } else {
                assembler_.ldr(first, at);
            }
            assembler_.rev(first, first);
        }
    }

    check_cached_access(access.word_count);
    assembler_.bind(resume);
}

std::pair<asmjit::Label, asmjit::Label> Aarch64BlockAssembler::add_memory_fallback(const MemoryAccess& access) {
    PendingExit fallback = make_memory_fallback(access);
    const std::pair labels = {fallback.label, fallback.resume};
    progress_.exits.push_back(std::move(fallback));
    return labels;
}

// The helper makes the access, and the next instruction starts another block: this one goes on with what it knew of the
// page buffers, which the helper may have changed.
void Aarch64BlockAssembler::emit_memory_fallback(const PendingExit& fallback) {
    assembler_.bind(fallback.label);
    if (tries_cached_rom(fallback)) {
        const asmjit::Label helper_path = assembler_.new_label();
        emit_cached_rom_load(fallback, helper_path);
        assembler_.bind(helper_path);
    }

    store_history(fallback.history, kAll);
    apply_cost_update(
        cost_update(fallback.totals_in_memory, fallback.totals, fallback.lines_in_memory, fallback.lines));
    call_instruction_helper(fallback.helper, progress_.pc_of(fallback.instruction_index));
    assembler_.cbnz(kResult, epilogue_);
    leave_through_link(fallback.target_pc, fallback.link);
}

// With the cache on a load from the flash costs what one from the RAM does but for its line, so that the main path can
// go on after it.
bool Aarch64BlockAssembler::tries_cached_rom(const PendingExit& fallback) const {
    const PlainMemory& memory = *progress_.plan.plain_memory;
    return fallback.load_size != 0 && memory.rom_size != 0 && fallback.cached_access == CachedAccess::Load &&
           progress_.plan.cache_mode.enabled && memory.rom_base < progress_.plan.cost_model->cfg.flash_end;
}

// (a single load's address is in w0 before its first branch here)
void Aarch64BlockAssembler::emit_cached_rom_load(const PendingExit& fallback, const asmjit::Label& helper_path) {
    const PlainMemory& memory = *progress_.plan.plain_memory;
    const CostModel& model = *progress_.plan.cost_model;

    subtract_constant(w16, kAccessAddress, memory.rom_base);
    compare_constant(w16, memory.rom_size);
    assembler_.b_hs(helper_path);
    if (fallback.load_size > 1) {
        assembler_.tst(kAccessAddress, asmjit::imm(fallback.load_size - 1));
        assembler_.b_ne(helper_path);
    }
    // (the model's flash can end before the memory does)
    if (uint64_t{memory.rom_base} + memory.rom_size > model.cfg.flash_end) {
        compare_constant(kAccessAddress, model.cfg.flash_end);
        assembler_.b_hs(helper_path);
    }
    assembler_.ldr(x2, context_field(offsetof(BlockContext, plain_rom_pages)));
    assembler_.lsr(w17, w16, asmjit::imm(memory.page_shift));
    assembler_.ldrb(w17, ptr(x2, x17));
    assembler_.tbz(w17, asmjit::imm(std::countr_zero(kPlainLoad)), helper_path);
    assembler_.ldr(x2, context_field(offsetof(BlockContext, plain_rom_bytes)));
    load_bytes(slot(fallback.load_register), ptr(x2, x16), fallback.load_size);

    // As check_cached_access().
    const asmjit::Label miss = assembler_.new_label();
    const asmjit::Label done = assembler_.new_label();
    assembler_.ldr(kCostValue.w(), cost_field(kCostDataWaysOffset));
    assembler_.lsr(kCostOther.w(), kAccessAddress, asmjit::imm(cache::kLineShift));
    load_constant(x2, address_of(model.flash_presence()));
    assembler_.ldrb(kCostOther.w(), ptr(x2, kCostOther));
    assembler_.tst(kCostOther.w(), kCostValue.w());
    assembler_.b_eq(miss);
    store_access_kind({.base = kAccessAddress}, 0);
    assembler_.b(done);
    assembler_.bind(miss);
    emit_cost_call({.function = &call_with_since<&CostModel::jit_cacheable_load>,
                    .address = {.base = kAccessAddress},
                    .history = fallback.history});
    assembler_.bind(done);

    if (fallback.dynamic_pair) {
        store_history(fallback.history, kPair);
        charge_access_pair();
    }
    assembler_.b(fallback.resume);
}

// (PSR's bits but C and the register file change only in helpers, so CpuState has them)
void Aarch64BlockAssembler::leave_to_helper_if_user(const HelperCall& helper) {
    const asmjit::Label helper_instead = add_helper_instead(helper).label;
    assembler_.ldr(w17, ptr(kState, offsetof(CpuState, psr)));
    assembler_.tst(w17, asmjit::imm(psr::kS));
    assembler_.b_eq(helper_instead);
}

void Aarch64BlockAssembler::read_control_register(const ControlRegisterMove& move) {
    leave_to_helper_if_user(move.helper);
    charge_dynamic_cost();
    if (move.number != control::kPsr) {
        assembler_.ldr(slot(move.rx), control_home(move.number));
        return;
    }
    // CpuState::read_psr
    static_assert(psr::kC == 1 && psr::kAf == 2);
    assembler_.ldr(w17, ptr(kState, offsetof(CpuState, psr)));
    assembler_.and_(w17, w17, asmjit::imm(~(psr::kC | psr::kAf)));
    assembler_.ldr(w16, ptr(kState, offsetof(CpuState, af)));
    assembler_.orr(w17, w17, w16, lsl(1));
    assembler_.orr(slot(move.rx), w17, slot(kConditionSlot));
}

void Aarch64BlockAssembler::write_control_register(const ControlRegisterMove& move) {
    leave_to_helper_if_user(move.helper);
    charge_dynamic_cost();
    assembler_.str(slot(move.rx), control_home(move.number));
}

// ---------------------------------------------------------------------- changes of flow

void Aarch64BlockAssembler::branch(bool if_set, uint32_t target) {
    const asmjit::Label taken = add_jump_exit(target).label;
    if (if_set) {
        assembler_.cbnz(slot(kConditionSlot), taken);
    } else {
        assembler_.cbz(slot(kConditionSlot), taken);
    }
}

void Aarch64BlockAssembler::jump(uint32_t target) {
    if (progress_.charge.taken_by_seq.dynamic) {
        store_pending_history(kSeq);
    }
    charge_by_seq(progress_.charge.taken_by_seq);
    reset_history_if_taken();
    leave_for(target);
}

// (the target in w0 and next_pc before r15 gets the return address: jsr r15 goes to what it was)
void Aarch64BlockAssembler::dynamic_jump(const DynamicJump& jump) {
    if (jump.target_register) {
        // (jmp and jsr take it as even)
        assembler_.and_(w0, slot(*jump.target_register), asmjit::imm(0xFFFF'FFFEu));
    } else {
        load_constant(x16, address_of(jump.target_literal));
        load_bytes(w0, ptr(x16), 4);
    }
    assembler_.str(w0, context_field(offsetof(BlockContext, next_pc)));

    charge_dynamic_cost();
    // With the code uncached the cost of jmp and jsr depends on the target.
    if (!progress_.plan.cache_mode.code_cached && jump.target_register) {
        emit_cost_call({.function = &call_jump,
                        .address = {.base = w0},
                        .argument = progress_.pc(),
                        .history = pending_history_});
        assembler_.ldr(w0, context_field(offsetof(BlockContext, next_pc)));
    }
    reset_history_if_taken();
    store_pending_history(kAll);
    if (jump.return_address) {
        move_constant(kLinkRegister, *jump.return_address);
    }
    apply_cost_update(progress_.catch_up(progress_.accounted, progress_.lines));

    if (jump.target_literal != nullptr) {
        const asmjit::Label changed = assembler_.new_label();
        load_constant(w17, jump.expected_target);
        assembler_.cmp(w0, w17);
        assembler_.b_ne(changed);
        leave_through_link(jump.expected_target, progress_.allocate_chain_link());
        assembler_.bind(changed);
    }
    assembler_.bl(asmjit::imm(shared_dispatch_));
    assembler_.cbz(x16, epilogue_);
    assembler_.br(x16);
}

// ---------------------------------------------------------------------- helpers and exits

void Aarch64BlockAssembler::helper_when_cost_word_equals(const CostWordGuard& guard) {
    const asmjit::Label helper_instead = add_helper_instead(guard.helper).label;
    assembler_.ldr(kCostValue.w(), cost_field(guard.offset));
    compare_constant(kCostValue.w(), guard.value);
    assembler_.b_eq(helper_instead);
}

void Aarch64BlockAssembler::emit_helper_instead(const PendingExit& exit) {
    const uint32_t pc = progress_.pc_of(exit.instruction_index);
    assembler_.bind(exit.label);
    store_history(exit.history, kAll);
    // (a helper that jumps sets it again)
    load_constant(w16, pc + kInstructionSize);
    assembler_.str(w16, context_field(offsetof(BlockContext, next_pc)));
    apply_cost_update(cost_update(exit.totals_in_memory, exit.totals, exit.lines_in_memory, exit.lines));
    call_instruction_helper(exit.helper, pc);
    assembler_.b(epilogue_);
}

void Aarch64BlockAssembler::run_instruction_helper(const HelperCall& helper) {
    apply_cost_update(progress_.catch_up(progress_.totals_for_helper(), progress_.lines_before));
    call_instruction_helper(helper, progress_.pc());
    assembler_.cbnz(kResult, epilogue_);
    progress_.forget_after_helper();
}

void Aarch64BlockAssembler::call_instruction_helper(const HelperCall& helper, uint32_t pc) {
    assembler_.bl(asmjit::imm(shared_store_guest_));
    assembler_.mov(x0, kContext);
    load_constant(x1, helper.insn_bits);
    load_constant(w2, pc);
    load_constant(x16, address_of(helper.function));
    assembler_.blr(x16);
    assembler_.bl(asmjit::imm(shared_load_guest_));
}

// What the engine checks before it runs a block, so that a chained run ends where one through the engine does.
void Aarch64BlockAssembler::leave_through_link(uint32_t target_pc, ChainLink* link) {
    if (link == nullptr) {
        return;
    }
    link->target_pc = target_pc;
    link->entry = unchained_entry();
    load_constant(x1, address_of(link));
    assembler_.ldr(x2, ptr(x1, offsetof(ChainLink, required_cycles)));
    assembler_.add(x2, kCycles, x2);
    assembler_.cmp(x2, kLimit);
    assembler_.b_hi(unchained_);
    const LinkSite site{.link = link, .branch = assembler_.new_label()};
    assembler_.bind(site.branch);
    assembler_.b(asmjit::imm(shared_unchained_));
    link_sites_.push_back(site);
}

// ---------------------------------------------------------------------- what it costs

void Aarch64BlockAssembler::advance_cycles(int64_t amount) {
    if (amount > 0) {
        assembler_.add(kCycles, kCycles, asmjit::imm(amount));
    } else if (amount < 0) {
        assembler_.sub(kCycles, kCycles, asmjit::imm(-amount));
    }
}

void Aarch64BlockAssembler::apply_cost_update(const CostUpdate& update) {
    advance_cycles(update.cycles);
    for (const CostUpdate::Addition& addition : update.additions) {
        add_to_cost_field(addition.offset, addition.amount);
    }
    for (const CostUpdate::LineStore& store : update.line_stores) {
        store_cost_word(store.line, store.offset);
    }
}

void Aarch64BlockAssembler::add_to_cost_field(int32_t offset, uint64_t amount) {
    assembler_.ldr(kCostOther, cost_field(offset));
    assembler_.add(kCostOther, kCostOther, asmjit::imm(amount));
    assembler_.str(kCostOther, cost_field(offset));
}

void Aarch64BlockAssembler::store_cost_word(uint32_t value, int32_t offset) {
    if (value == 0) {
        assembler_.str(wzr, cost_field(offset));
        return;
    }
    load_constant(kCostValue.w(), value);
    assembler_.str(kCostValue.w(), cost_field(offset));
}

void Aarch64BlockAssembler::charge_dynamic_cost() {
    for (const PageBufferCheck& check : progress_.charge.checks) {
        check_page_buffer(check);
    }
    if (progress_.charge.multiplier) {
        charge_multiplier(*progress_.charge.multiplier);
    }
    if (progress_.charge.lrw_read != 0) {
        store_cost_word(progress_.charge.lrw_read, kCostLrwReadOffset);
    }
    if (progress_.charge.uncached_literal) {
        call_uncached_literal(*progress_.charge.uncached_literal);
    }
}

void Aarch64BlockAssembler::check_page_buffer(const PageBufferCheck& check) {
    PendingExit miss;
    miss.kind = PendingExit::Kind::PageBufferMiss;
    miss.label = assembler_.new_label();
    miss.resume = assembler_.new_label();
    miss.check = check;
    assembler_.ldr(kCostValue.w(), cost_field(buffer_line_offset(check.buffer)));
    compare_constant(kCostValue.w(), check.line);
    assembler_.b_ne(miss.label);
    assembler_.bind(miss.resume);
    progress_.exits.push_back(std::move(miss));
    progress_.note_checked(check);
}

void Aarch64BlockAssembler::emit_page_buffer_miss(const PendingExit& miss) {
    const PageBufferCheck& check = miss.check;
    assembler_.bind(miss.label);
    store_cost_word(check.line, buffer_line_offset(check.buffer));
    if (check.fetch && progress_.plan.cost_model->cfg.uncached_fold) {
        emit_fetch_miss_wait(check);
    } else {
        advance_cycles(check.wait_cycles);
        add_to_cost_field(check.fetch ? kCostFetchOffPageOffset : kCostDataOffPageOffset, 1);
    }
    assembler_.b(miss.resume);
}

// CostModel::uncached_fetch_miss
void Aarch64BlockAssembler::emit_fetch_miss_wait(const PageBufferCheck& check) {
    const asmjit::Label counted = assembler_.new_label();
    const asmjit::Label full = assembler_.new_label();
    const asmjit::Label done = assembler_.new_label();
    const Gp value = kCostValue.w();
    const Gp other = kCostOther.w();

    // nothing in the two lines of a loop that folds (loop_line is the first and one)
    assembler_.ldr(value, cost_field(kCostLoopLineOffset));
    assembler_.cbz(value, counted);
    load_constant(other, check.line + 1);
    assembler_.sub(other, other, value);
    assembler_.cmp(other, asmjit::imm(1));
    assembler_.b_ls(done);

    // the wait, less what a mult in the line before overlapped
    assembler_.bind(counted);
    add_to_cost_field(kCostFetchOffPageOffset, 1);
    assembler_.ldr(value, cost_field(kCostOverlapLineOffset));
    load_constant(other, check.line - 1);
    assembler_.cmp(value, other);
    assembler_.b_ne(full);
    assembler_.ldr(value, cost_field(kCostOverlapOffset));
    assembler_.sub(kCycles, kCycles, kCostValue);
    assembler_.str(wzr, cost_field(kCostOverlapOffset));
    assembler_.bind(full);
    advance_cycles(check.wait_cycles);
    assembler_.bind(done);
}

// CostModel::multiply_extra
void Aarch64BlockAssembler::charge_multiplier(const MultiplierCycles& multiplier) {
    const Gp extra = kCostValue.w();
    assembler_.add(extra, slot(multiplier.multiplier_register), asmjit::imm(0x8000));
    assembler_.lsr(extra, extra, asmjit::imm(16));
    assembler_.cmp(extra, asmjit::imm(0));
    assembler_.cset(extra, CondCode::kNE);
    assembler_.add(kCycles, kCycles, kCostValue);
    if (multiplier.overlap_pc) {
        const asmjit::Label resume = assembler_.new_label();
        assembler_.cbnz(extra, add_cost_call(&call_without_history<&CostModel::jit_earn_overlap>,
                                             {.constant = *multiplier.overlap_pc}, 1, resume));
        assembler_.bind(resume);
    }
}

// ---------------------------------------------------------------------- the history

void Aarch64BlockAssembler::charge_when_seq_not_zero(uint32_t cycles) {
    store_pending_history(kSeq);
    assembler_.ldr(kCostValue.w(), cost_field(kCostSeqOffset));
    load_constant(kCostOther.w(), cycles);
    assembler_.cmp(kCostValue.w(), asmjit::imm(0));
    assembler_.csel(kCostValue.w(), kCostOther.w(), wzr, CondCode::kNE);
    assembler_.add(kCycles, kCycles, kCostValue);
}

void Aarch64BlockAssembler::store_history(const PendingHistory& history, uint8_t parts) {
    constexpr int8_t kNone = PendingHistory::kNone;
    if ((parts & kSeq) != 0 && history.seq != kNone) {
        store_cost_word(uint32_t(history.seq), kCostSeqOffset);
    } else if ((parts & kSeq) != 0 && history.seq_increments != 0) {
        assembler_.ldr(kCostValue.w(), cost_field(kCostSeqOffset));
        assembler_.add(kCostValue.w(), kCostValue.w(), asmjit::imm(history.seq_increments));
        load_constant(kCostOther.w(), CostModel::kSeqCap);
        assembler_.cmp(kCostValue.w(), kCostOther.w());
        assembler_.csel(kCostValue.w(), kCostValue.w(), kCostOther.w(), CondCode::kLS);
        assembler_.str(kCostValue.w(), cost_field(kCostSeqOffset));
    }
    if ((parts & kSince) != 0 && history.since != kNone) {
        store_cost_word(uint32_t(history.since), kCostSinceOffset);
    } else if ((parts & kSince) != 0 && history.since_increments != 0) {
        assembler_.ldr(kCostValue.w(), cost_field(kCostSinceOffset));
        since_after_in_cost_value(history.since_increments);
        assembler_.str(kCostValue.w(), cost_field(kCostSinceOffset));
    }
    if ((parts & kPair) != 0 && history.pair != kNone) {
        store_cost_word(uint32_t(history.pair), kCostPairOffset);
    }
    if ((parts & kRest) != 0 && history.bus_phase != kNone) {
        store_cost_word(uint32_t(history.bus_phase), kCostBusPhaseOffset);
    }
    if ((parts & kRest) != 0 && history.prev_mem != kNone) {
        store_cost_word(uint32_t(history.prev_mem), kCostPrevMemOffset);
    }
    if ((parts & kRest) != 0 && history.fetch_line != PendingHistory::kNoFetchLine) {
        store_cost_word(history.fetch_line, kCostFetchLineOffset);
    }
}

void Aarch64BlockAssembler::store_pending_history(uint8_t parts) {
    store_history(pending_history_, parts);
    const PendingHistory none;
    if ((parts & kSeq) != 0) {
        pending_history_.seq = none.seq;
        pending_history_.seq_increments = 0;
    }
    if ((parts & kSince) != 0) {
        pending_history_.since = none.since;
        pending_history_.since_increments = 0;
    }
    if ((parts & kPair) != 0) {
        pending_history_.pair = none.pair;
    }
    if ((parts & kRest) != 0) {
        pending_history_.bus_phase = none.bus_phase;
        pending_history_.prev_mem = none.prev_mem;
        pending_history_.fetch_line = none.fetch_line;
    }
}

// kCostValue, a CostState::since_access, so many instructions on (CostModel::since_after).
void Aarch64BlockAssembler::since_after_in_cost_value(uint32_t increments) {
    const Gp since = kCostValue.w();
    if (increments >= PendingHistory::kSinceCap) {
        load_constant(kCostOther.w(), PendingHistory::kSinceCap);
        assembler_.cmp(since, kCostOther.w());
        assembler_.csel(since, since, kCostOther.w(), CondCode::kHI);
        return;
    }
    for (uint32_t step = 0; step < increments; step++) {
        assembler_.cmp(since, asmjit::imm(PendingHistory::kSinceCap));
        assembler_.cinc(since, since, CondCode::kLO);
    }
}

// On the main path: a change of flow that is always taken.
void Aarch64BlockAssembler::reset_history_if_taken() {
    if (!progress_.charge.history_reset_when_taken) {
        return;
    }
    const bool accessed_data = progress_.charge.taken_accesses_data;
    pending_history_.seq = PendingHistory::kNone;
    pending_history_.seq_increments = 0;
    if (progress_.plan.cache_mode.code_cached) {
        pending_history_ = pending_history_.kept_by_reset(accessed_data);
    }
    store_reset_history(accessed_data, progress_.charge.taken_by_seq.store_loop);
}

// On a taken branch's exit. What the reset overwrites need not be stored before.
void Aarch64BlockAssembler::emit_exit_history(const PendingExit& exit) {
    if (!exit.history_reset) {
        store_history(exit.history, kAll);
        return;
    }
    if (exit.taken_by_seq.dynamic) {
        store_history(exit.history, kSeq);
    }
    if (progress_.plan.cache_mode.code_cached) {
        store_history(exit.history.kept_by_reset(false), kSince);
    } else {
        store_history(exit.history, kPair | kRest);
    }
    charge_by_seq(exit.taken_by_seq);
    store_reset_history(false, exit.taken_by_seq.store_loop);
}

// What CostModel::history leaves after a taken change of flow. Uncached that is seq and the loop's line, which
// charge_by_seq() may have stored.
void Aarch64BlockAssembler::store_reset_history(bool accessed_data, bool keep_loop_line) {
    if (!progress_.plan.cache_mode.code_cached) {
        store_cost_word(0, kCostSeqOffset);
        if (!keep_loop_line) {
            store_cost_word(0, kCostLoopLineOffset);
        }
        return;
    }

    // (seq and pair, then bus_phase and prev_mem: 1 in the upper half)
    static_assert(kCostSeqOffset % 8 == 0 && kCostPairOffset == kCostSeqOffset + 4 &&
                  kCostBusPhaseOffset == kCostSeqOffset + 8 && kCostPrevMemOffset == kCostBusPhaseOffset + 4);
    if (accessed_data) {
        assembler_.mov(kCostValue, asmjit::imm(uint64_t{1} << 32));
        assembler_.stp(xzr, kCostValue, cost_field(kCostSeqOffset));
    } else {
        assembler_.stp(xzr, xzr, cost_field(kCostSeqOffset));
    }
    // (the wait that the target pays even if the cache holds it)
    static_assert(kCostLrwReadOffset == kCostFlowHeldOffset + 4);
    assembler_.ldr(kCostValue.w(), cost_field(kCostFlowHeldOffset));
    assembler_.add(kCycles, kCycles, kCostValue);
    assembler_.stp(wzr, wzr, cost_field(kCostFlowHeldOffset));
    static_assert(kCostBusyFreshOffset == kCostFetchLineOffset + 4);
    assembler_.mov(kCostValue.w(), asmjit::imm(CostState::kNoLine));
    assembler_.stp(kCostValue.w(), wzr, cost_field(kCostFetchLineOffset));
}

void Aarch64BlockAssembler::charge_by_seq(const SeqTable& table) {
    const auto charge = [&](const SeqTable::Range& range) {
        advance_cycles(range.cycles);
        if (table.store_loop) {
            store_cost_word(range.loop_line, kCostLoopLineOffset);
        }
    };
    if (!table.dynamic) {
        charge(table.ranges[0]);
        return;
    }

    const asmjit::Label done = assembler_.new_label();
    std::array<asmjit::Label, SeqTable::kMaxRanges> from;
    assembler_.ldr(kCostValue.w(), cost_field(kCostSeqOffset));
    for (uint32_t range = table.count - 1; range > 0; range--) {
        from[range] = assembler_.new_label();
        assembler_.cmp(kCostValue.w(), asmjit::imm(table.ranges[range].from));
        assembler_.b_hs(from[range]);
    }
    charge(table.ranges[0]);
    for (uint32_t range = 1; range < table.count; range++) {
        assembler_.b(done);
        assembler_.bind(from[range]);
        charge(table.ranges[range]);
    }
    assembler_.bind(done);
}

// CostModel::history's pairs: a load or store saves the cycle if the one before left kPairAccess, an lrw unless it left
// kPairLrw. Each that does not pair leaves its own.
void Aarch64BlockAssembler::charge_dynamic_pair(bool literal) {
    if (!progress_.charge.dynamic_pair) {
        return;
    }
    static_assert(CostModel::kPairAccess == 1 && CostModel::kPairLrw == 2 && CostModel::kPairSaving == 1);
    store_pending_history(kPair);
    if (!literal) {
        charge_access_pair();
        return;
    }
    const Gp pair = kCostValue.w();
    assembler_.ldr(pair, cost_field(kCostPairOffset));
    assembler_.lsr(pair, pair, asmjit::imm(1));
    assembler_.add(kCycles, kCycles, kCostValue);
    advance_cycles(-1);
    assembler_.eor(pair, pair, asmjit::imm(1));
    assembler_.lsl(pair, pair, asmjit::imm(1));
    assembler_.str(pair, cost_field(kCostPairOffset));
}

// (with the pair of the instruction before in memory)
void Aarch64BlockAssembler::charge_access_pair() {
    const Gp pair = kCostValue.w();
    assembler_.ldr(pair, cost_field(kCostPairOffset));
    assembler_.and_(pair, pair, asmjit::imm(1));
    assembler_.sub(kCycles, kCycles, kCostValue);
    assembler_.eor(pair, pair, asmjit::imm(1));
    assembler_.str(pair, cost_field(kCostPairOffset));
}

// ---------------------------------------------------------------------- the cache

asmjit::Label Aarch64BlockAssembler::add_cost_call(ModelCall function, const GuestAddress& address, uint32_t argument,
                                                   const asmjit::Label& resume) {
    cost_calls_.push_back({.entry = assembler_.new_label(),
                           .resume = resume,
                           .function = function,
                           .address = address,
                           .argument = argument,
                           .history = pending_history_});
    return cost_calls_.back().entry;
}

// (an address in w0 goes to w1 first)
void Aarch64BlockAssembler::emit_cost_call(const CostCall& call) {
    const auto known = std::ranges::find(kModelCalls, call.function);
    if (known == kModelCalls.end()) {
        throw JitError("a call of the cost model without shared code");
    }
    auto index = size_t(known - kModelCalls.begin());

    // A data access's miss reads the fetch's line, which the main path holds back; it stores the line again later. A
    // since_access that is known goes to memory the same way, and the call need not unpack it.
    if (index < kDataCalls) {
        if (call.history.fetch_line != PendingHistory::kNoFetchLine) {
            store_cost_word(call.history.fetch_line, kCostFetchLineOffset);
        }
        if (call.history.since != PendingHistory::kNone) {
            store_cost_word(uint32_t(call.history.since), kCostSinceOffset);
            index += kDataCalls;
        }
    }

    if (call.address.base) {
        assembler_.add(w1, *call.address.base, asmjit::imm(call.address.constant));
    } else {
        load_constant(w1, call.address.constant);
    }
    load_constant(x0, address_of(progress_.plan.cost_model));
    load_constant(w2, call.argument);
    load_constant(w3, encode_pending_history(call.history));
    assembler_.bl(asmjit::imm(shared_model_calls_[index]));
    assembler_.add(kCycles, kCycles, w0, sxtw(0));
}

// (the model reads and changes CostState as the interpreter has it after the instruction's fetch)
void Aarch64BlockAssembler::call_uncached_literal(const UncachedLiteral& literal) {
    apply_cost_update(progress_.catch_up(progress_.accounted, progress_.lines));
    store_pending_history(kAll);
    emit_cost_call({.function = &call_without_history<&CostModel::jit_uncached_literal>,
                    .address = {.constant = literal.address},
                    .argument = literal.argument});
    progress_.forget_after_helper();
}

// The flag Z: no instruction way has the line.
void Aarch64BlockAssembler::test_instruction_ways(const uint8_t* presence) {
    const uint32_t ways = progress_.plan.cache_mode.instruction_ways;
    load_constant(kCostOther, address_of(presence));
    assembler_.ldrb(kCostOther.w(), ptr(kCostOther));
    if (is_logical_immediate(ways)) {
        assembler_.tst(kCostOther.w(), asmjit::imm(ways));
    } else {
        load_constant(kCostValue.w(), ways);
        assembler_.tst(kCostOther.w(), kCostValue.w());
    }
}

// CostModel::fetch_line_enter
void Aarch64BlockAssembler::check_fetch_line(const FetchLineCheck& check) {
    const CostConfig& config = progress_.plan.cost_model->cfg;
    const bool prefetches = config.prefetch_places != 0;
    const GuestAddress address{.constant = check.pc};
    const asmjit::Label done = assembler_.new_label();
    if (!check.known_other) {
        assembler_.ldr(kCostValue.w(), cost_field(kCostFetchLineOffset));
        compare_constant(kCostValue.w(), check.line);
        assembler_.b_eq(done);
    }
    // (on either way: memory has this line already, or gets it where something reads it)
    pending_history_.fetch_line = check.line;

    // (the model first places a prefetch that the line before has left)
    if (prefetches) {
        static_assert(CostState::kNoLine == ~0u);
        assembler_.ldr(kCostOther.w(), cost_field(kCostPrefetchPendingOffset));
        assembler_.cmn(kCostOther.w(), asmjit::imm(1));
        assembler_.b_ne(add_cost_call(&call_fetch_line, address, check.plan, done));
    }
    if (check.presence != nullptr) {
        test_instruction_ways(check.presence);
        assembler_.b_eq(add_cost_call(&call_fetch_miss, address, check.plan, done));
        // (a line in this set that a prefetch placed and no fetch has entered: whether it is this one)
        if (prefetches) {
            const int32_t set = int32_t(cache::set_of(check.pc) * cache::kWays);
            assembler_.ldr(kCostOther.w(), cost_field(kCostPrefetchedOffset + set));
            assembler_.cbnz(kCostOther.w(), add_cost_call(&call_fetch_line, address, check.plan, done));
        }
    }
    static_assert(kCostFlowHeldOffset == kCostFlowPendingOffset + 4);
    assembler_.stp(wzr, wzr, cost_field(kCostFlowPendingOffset));
    if (prefetches) {
        const bool from_fills = config.prefetch_places == CostConfig::kPrefetchFromFills;
        store_cost_word(from_fills ? check.line : CostState::kNoLine, kCostPrefetchLineOffset);
    }
    assembler_.bind(done);
}

// CostModel::prefetch_place
void Aarch64BlockAssembler::check_prefetch(const PrefetchCheck& check) {
    const asmjit::Label done = assembler_.new_label();
    load_constant(kCostValue.w(), check.line);
    assembler_.ldr(kCostOther.w(), cost_field(kCostPrefetchLineOffset));
    assembler_.cmp(kCostOther.w(), kCostValue.w());
    if (check.reads_seq) {
        assembler_.b_ne(add_cost_call(&call_prefetch, {.constant = check.pc}, 0, done));
        assembler_.bind(done);
        return;
    }
    assembler_.b_eq(done);
    assembler_.str(kCostValue.w(), cost_field(kCostPrefetchLineOffset));
    if (check.next_presence != nullptr) {
        test_instruction_ways(check.next_presence);
        assembler_.b_eq(add_cost_call(&call_prefetch, {.constant = check.pc}, 0, done));
    }
    assembler_.bind(done);
}

// CostModel::literal, of one that the cache can hold
void Aarch64BlockAssembler::check_cached_literal(uint32_t address, const uint8_t* presence) {
    const CostConfig& config = progress_.plan.cost_model->cfg;
    const bool own_since = progress_.charge.literal_since;
    const asmjit::Label done = assembler_.new_label();
    load_constant(kCostOther, address_of(presence));
    assembler_.ldrb(kCostOther.w(), ptr(kCostOther));
    assembler_.ldr(kCostValue.w(), cost_field(kCostDataWaysOffset));
    assembler_.tst(kCostOther.w(), kCostValue.w());
    assembler_.b_eq(add_cost_call(own_since ? &call_with_since<&CostModel::jit_cacheable_load, true>
                                            : &call_with_since<&CostModel::jit_cacheable_load>,
                                  {.constant = address}, progress_.charge.literal_use ? 1 : 0, done));
    if (config.literal_keeps_history == 0 || address >= config.flash_end) {
        store_access_kind({.constant = address}, 0);
    }
    if (own_since) {
        PendingHistory after = pending_history_;
        after.merge({.since = HistoryCommit::kIncrement});
        store_history(after, kSince);
        pending_history_.since = PendingHistory::kNone;
        pending_history_.since_increments = 0;
    }
    assembler_.bind(done);
}

// CostModel::cached_data for an access to the plain memory, which has been made, with its address in w0 and the offset
// in w16.
void Aarch64BlockAssembler::check_cached_access(uint32_t words) {
    const CostModel& model = *progress_.plan.cost_model;
    const GuestAddress address{.base = kAccessAddress};
    const GuestAddress last_word{.base = kAccessAddress, .constant = words != 0 ? (words - 1) * 4 : 0};
    const Gp data_ways = kCostValue.w();
    const asmjit::Label done = assembler_.new_label();
    if (progress_.charge.cached_access == CachedAccess::None) {
        return;
    }
    assembler_.ldr(data_ways, cost_field(kCostDataWaysOffset));
    switch (progress_.charge.cached_access) {
        case CachedAccess::None: return;
        case CachedAccess::Load:
            if (progress_.plan.plain_memory->base != model.cfg.ram_lo) {
                subtract_constant(w16, kAccessAddress, model.cfg.ram_lo);
            }
            assembler_.lsr(kCostOther.w(), w16, asmjit::imm(cache::kLineShift));
            load_constant(x2, address_of(model.ram_presence()));
            assembler_.ldrb(kCostOther.w(), ptr(x2, kCostOther));
            assembler_.tst(kCostOther.w(), data_ways);
            assembler_.b_eq(add_cost_call(&call_with_since<&CostModel::jit_cacheable_load>, address, 0, done));
            store_access_kind(address, 0);
            break;
        case CachedAccess::Store:
            assembler_.cbz(data_ways, add_cost_call(&call_with_since<&CostModel::jit_data>, address, 1, done));
            charge_store_after_fill(address);
            break;
        case CachedAccess::ListLoad:
            check_cached_list(words,
                              add_cost_call(&call_with_since<&CostModel::jit_register_list>, address, words, done));
            store_access_kind(last_word, 0);
            break;
        case CachedAccess::ListStore:
            assembler_.cbz(data_ways, add_cost_call(&call_with_since<&CostModel::jit_register_list>, address,
                                                    words | 0x8000'0000, done));
            charge_store_after_fill(last_word);
            break;
    }
    assembler_.bind(done);
}

// Goes on if one data way holds all the lines of a list; lines in several ways are the model's to work out. The lines'
// presence is ANDed: the last word's, and from the first word's on as many as the list has at any alignment.
void Aarch64BlockAssembler::check_cached_list(uint32_t words, const asmjit::Label& call) {
    const CostModel& model = *progress_.plan.cost_model;
    const uint32_t last_word = (words - 1) * 4;
    const Gp held = w16;
    assembler_.cbz(kCostValue.w(), call);
    subtract_constant(w17, kAccessAddress, model.cfg.ram_lo);
    assembler_.add(w1, w17, asmjit::imm(last_word));
    assembler_.lsr(w17, w17, asmjit::imm(cache::kLineShift));
    assembler_.lsr(w1, w1, asmjit::imm(cache::kLineShift));
    load_constant(x2, address_of(model.ram_presence()));
    assembler_.ldrb(held, ptr(x2, x1));
    assembler_.add(x2, x2, x17);
    for (uint32_t line = 0; line <= last_word / cache::kLineBytes; line++) {
        assembler_.ldrb(w17, ptr(x2, int32_t(line)));
        assembler_.and_(held, held, w17);
    }
    assembler_.tst(held, kCostValue.w());
    assembler_.b_eq(call);
}

// A store soon after a fill waits for the rest of it.
void Aarch64BlockAssembler::charge_store_after_fill(const GuestAddress& last_word) {
    const CostConfig& config = progress_.plan.cost_model->cfg;
    const uint32_t within = config.store_after_fill_within;
    const bool known = pending_history_.since != PendingHistory::kNone;
    const bool can_be_near = known ? uint32_t(pending_history_.since) < within : within != 0;
    if (config.fill_ws > config.fill_first_ws && can_be_near) {
        const asmjit::Label no_fill = assembler_.new_label();
        if (!known && within <= CostConfig::kSinceFlow) {
            assembler_.ldr(kCostValue.w(), cost_field(kCostSinceOffset));
            since_after_in_cost_value(pending_history_.since_increments);
            assembler_.cmp(kCostValue.w(), asmjit::imm(within));
            assembler_.b_hs(no_fill);
        }
        assembler_.ldr(kCostValue.w(), cost_field(kCostFillStreakOffset));
        assembler_.cmp(kCostValue.w(), asmjit::imm(CostState::kStreakFill));
        assembler_.b_ne(no_fill);
        advance_cycles(config.fill_ws - config.fill_first_ws);
        assembler_.bind(no_fill);
    }
    store_access_kind(last_word, CostState::kStreakStore);
}

// CostState::fill_streak after an access that hit: kStreakFilled in the line of the last fill, else `other_kind`, which
// is 0 or kStreakStore.
void Aarch64BlockAssembler::store_access_kind(const GuestAddress& address, uint32_t other_kind) {
    static_assert(CostState::kStreakFilled == CostState::kStreakStore + 1);
    const Gp kind = kCostValue.w();
    assembler_.ldr(kCostOther.w(), cost_field(kCostDataLineOffset));
    if (!address.base) {
        load_constant(kind, address.constant >> cache::kLineShift);
        assembler_.cmp(kCostOther.w(), kind);
    } else if (address.constant != 0) {
        assembler_.add(kind, *address.base, asmjit::imm(address.constant));
        assembler_.cmp(kCostOther.w(), kind, lsr(cache::kLineShift));
    } else {
        assembler_.cmp(kCostOther.w(), *address.base, lsr(cache::kLineShift));
    }
    if (other_kind == 0) {
        load_constant(kind, CostState::kStreakFilled);
        assembler_.csel(kind, kind, wzr, CondCode::kEQ);
    } else {
        load_constant(kind, CostState::kStreakStore);
        assembler_.cinc(kind, kind, CondCode::kEQ);
    }
    assembler_.str(kind, cost_field(kCostFillStreakOffset));
}

// ---------------------------------------------------------------------- the block

void Aarch64BlockAssembler::begin_block(const BlockPlan& plan) {
    restart_code();
    progress_.begin(plan);
    pending_history_ = PendingHistory{};
    epilogue_ = assembler_.new_label();
    unchained_ = assembler_.new_label();
    cost_calls_.clear();
    link_sites_.clear();
    pool_.clear();
    pool_open_ = true;
}

// (the fetch and a literal before the instruction has anything in a scratch register: a miss calls the model)
void Aarch64BlockAssembler::begin_instruction(uint32_t index, InstructionForm form, const InstructionCharge& charge) {
    progress_.advance(index, charge);
    commit_history(charge.commit);
    if (form == InstructionForm::Helper) {
        store_pending_history(kAll);
        return;
    }
    if (charge.guard) {
        helper_when_cost_word_equals(*charge.guard);
    }
    if (charge.fetch_line) {
        check_fetch_line(*charge.fetch_line);
    }
    if (charge.prefetch) {
        check_prefetch(*charge.prefetch);
    }
    if (charge.drops_prefetch) {
        store_cost_word(CostState::kNoLine, kCostPrefetchPendingOffset);
    }
    if (charge.literal_address) {
        check_cached_literal(*charge.literal_address, charge.literal_presence);
    }
}

std::expected<NativeBlock, AllocationError> Aarch64BlockAssembler::finish(CodeMemory& memory) {
    for (const PendingExit& exit : progress_.exits) {
        emit_pending_exit(exit);
    }
    for (const CostCall& call : cost_calls_) {
        assembler_.bind(call.entry);
        emit_cost_call(call);
        assembler_.b(call.resume);
    }
    assembler_.bind(epilogue_);
    assembler_.b(asmjit::imm(shared_epilogue_));
    assembler_.bind(unchained_);
    assembler_.b(asmjit::imm(shared_unchained_));

    pool_open_ = false;
    if (!pool_.empty()) {
        assembler_.align(asmjit::AlignMode::kData, sizeof(uint64_t));
    }
    for (const auto& [value, label] : pool_) {
        assembler_.bind(label);
        assembler_.embed_uint64(value);
    }

    if (progress_.out_of_chain_links) {
        return std::unexpected(AllocationError::kOutOfCodeMemory);
    }
    errors_.throw_if_failed("AArch64 code");
    const auto installed = install_code(code_, memory);
    if (!installed) {
        return std::unexpected(installed.error());
    }
    const uint64_t base = reinterpret_cast<uint64_t>(*installed);
    for (const LinkSite& site : link_sites_) {
        site.link->patch_site = reinterpret_cast<uint32_t*>(base + code_.label_offset(site.branch.id()));
        site.link->unfilled_site = reinterpret_cast<uint32_t*>(shared_unchained_);
    }
    return reinterpret_cast<NativeBlock>(*installed);
}

}  // namespace

std::unique_ptr<BlockAssembler> make_block_assembler() {
    return std::make_unique<Aarch64BlockAssembler>();
}

}  // namespace sim::mcore::jit

#endif
