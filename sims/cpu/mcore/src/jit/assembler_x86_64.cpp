// The x86-64 BlockAssembler (System V AMD64).
//
// The registers:
//   rbp            the CpuState
//   r15            CpuState::cycles
//   rax, rcx, rdx  scratch; eax a helper's result and the block's, cl the count of a shift
//   kResident      the guest's most used registers, and C, for the whole run
//   r10, r11       the spill pool: the other registers of the guest, a few at a time within a block (SpillState)
//
// A plain access has the address in eax, then its offset in the plain memory; what it costs uses ecx and rdx and leaves
// eax alone.
//
// Blocks run in one frame, which a trampoline at the start of the code memory makes: it saves the callee's registers,
// copies what stays the same for the run out of the BlockContext (Frame) and loads the guest's registers. A block jumps
// to the shared epilogue to go back, or into the next block.
#if defined(__x86_64__)

#include <asmjit/x86.h>

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

#include "jit/asmjit_support.h"

namespace sim::mcore::jit {

namespace {

using namespace asmjit::x86;

constexpr Gp kState = rbp;
constexpr Gp kCycles = r15;
constexpr Gp kResult = eax;
constexpr Gp kFirstArgument = rdi;
constexpr Gp kSecondArgument = rsi;
constexpr Gp kThirdArgument = rdx;

constexpr Gp kCostBase = rdx;   // the CostState
constexpr Gp kCostValue = rcx;  // one of its values

using SlotSet = std::bitset<kSlotCount>;

// By slot; an invalid register for those that are not resident.
const std::array<Gp, kSlotCount> kResident = {
    r12,  Gp(), r9,   r13,  r14,  rdi,  r8,   rsi,   // r0 to r7
    Gp(), Gp(), Gp(), Gp(), Gp(), Gp(), Gp(), Gp(),  // r8 to r15
    rbx,                                             // C
};

constexpr std::array<Gp, 2> kSpillPool = {r10, r11};
constexpr uint32_t kNoOwner = ~0u;

constexpr std::array<Gp, 6> kCalleeSaved = {rbx, rbp, r12, r13, r14, r15};
// What a call of the model has to keep of the guest's registers; it keeps the rest itself.
constexpr std::array<Gp, 6> kCallerSavedGuest = {rsi, rdi, r8, r9, r10, r11};

constexpr int32_t kPushBytes = 8;
constexpr int32_t kCallDepth = 8;  // the frame is so much higher in code that a block called

// The frame, at rsp in a block.
namespace frame {
constexpr int32_t kContext = 0;
constexpr int32_t kPlainBytes = 8;
constexpr int32_t kPlainPages = 16;
constexpr int32_t kStoreBarrier = 24;
constexpr int32_t kLimit = 32;
constexpr int32_t kJumpTable = 40;
constexpr int32_t kCostState = 48;
constexpr int32_t kRomBytes = 56;
constexpr int32_t kRomPages = 64;
constexpr int32_t kBytes = 72;
static_assert((kCallDepth + int32_t(kCalleeSaved.size()) * kPushBytes + kBytes) % 16 == 0);

// Where each comes from in the BlockContext.
constexpr std::array<std::pair<int32_t, size_t>, 8> kCopied = {{
    {kPlainBytes, offsetof(BlockContext, plain_bytes)},
    {kPlainPages, offsetof(BlockContext, plain_pages)},
    {kStoreBarrier, offsetof(BlockContext, plain_store_barrier)},
    {kLimit, offsetof(BlockContext, limit)},
    {kJumpTable, offsetof(BlockContext, jump_table)},
    {kCostState, offsetof(BlockContext, cost_state)},
    {kRomBytes, offsetof(BlockContext, plain_rom_bytes)},
    {kRomPages, offsetof(BlockContext, plain_rom_pages)},
}};
}  // namespace frame

constexpr uint32_t kJumpEntryShift = std::countr_zero(sizeof(JumpTableEntry));

// (asmjit takes a 32-bit operation's immediate as signed)
asmjit::Imm imm32(uint32_t value) {
    return asmjit::imm(int32_t(value));
}
template <typename T>
asmjit::Imm address_of(T* pointer) {
    return asmjit::imm(reinterpret_cast<uint64_t>(pointer));
}

bool is_resident(uint32_t slot) {
    return kResident[slot].is_valid();
}
Mem slot_home(uint32_t slot) {
    const size_t offset = slot == kConditionSlot ? offsetof(CpuState, c) : offsetof(CpuState, r) + slot * 4;
    return dword_ptr(kState, int32_t(offset));
}
Mem control_home(uint32_t number) {
    return dword_ptr(kState, int32_t(offsetof(CpuState, cr) + number * 4));
}
Mem frame_field(int32_t offset, int32_t depth = 0) {
    return qword_ptr(rsp, offset + depth);
}
Mem cost_word(int32_t offset) {
    return dword_ptr(kCostBase, offset);
}

// What the spill pool has at a point of the block.
struct SpillState {
    std::array<uint32_t, kSpillPool.size()> owner{kNoOwner, kNoOwner};
    SlotSet loaded;   // the register has the value
    SlotSet changed;  // and CpuState another

    std::optional<uint32_t> holder_of(uint32_t slot) const {
        for (uint32_t index = 0; index < owner.size(); index++) {
            if (owner[index] == slot) {
                return index;
            }
        }
        return std::nullopt;
    }
};

// A PendingExit::MemoryFallback's: the pool at the branch, and a single load's address and destination.
struct FallbackDetail {
    SpillState pool;
    Gp base;
    uint32_t displacement = 0;
    Gp destination;
};

// eax times `scale` plus `constant`, or `constant` alone.
struct GuestAddress {
    bool from_eax = false;
    uint32_t scale = 1;
    uint32_t constant = 0;
};

// The model's functions that native code calls.
constexpr std::array<ModelCall, 10> kModelCalls = {&call_fetch_miss,
                                                   &call_fetch_line,
                                                   &call_prefetch,
                                                   &call_with_since<&CostModel::jit_data>,
                                                   &call_with_since<&CostModel::jit_cacheable_load>,
                                                   &call_with_since<&CostModel::jit_cacheable_load, true>,
                                                   &call_with_since<&CostModel::jit_register_list>,
                                                   &call_jump,
                                                   &call_without_history<&CostModel::jit_earn_overlap>,
                                                   &call_without_history<&CostModel::jit_uncached_literal>};

class X86BlockAssembler final : public HostBlockAssembler {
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
    void move_register(uint32_t rx, uint32_t ry) override;
    void move_constant(uint32_t rx, uint32_t value) override;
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
    void install_access_checks(const PlainMemory& memory);
    void move_guest_registers(bool to_state);

    // ---------------------------------------------------------------------- the guest's registers
    // The register of a slot that an operation reads, changes or sets. It takes its sources first, so that one that is
    // both gets loaded. One that is not resident comes into the pool, in place of the one not used the longest.
    Gp read_slot(uint32_t slot);
    Gp modify_slot(uint32_t slot);
    Gp overwrite_slot(uint32_t slot);
    // For a value that comes only after a branch out of the main path: note_overwritten() follows it.
    Gp reserve_slot(uint32_t slot);
    void note_overwritten(uint32_t slot);
    Gp take_pool_register(uint32_t slot);
    Gp register_of(uint32_t slot) const;  // invalid: only CpuState has it
    void drop_from_pool(uint32_t slot);   // its home is about to be stored
    void write_back_pool(const SpillState& state);
    // C = whether the host's condition holds.
    void set_condition(const Gp& condition, CondCode when);

    // ---------------------------------------------------------------------- what it costs
    void advance_cycles(int64_t amount);
    void apply_cost_update(const CostUpdate& update) override;
    void load_cost_base() { assembler_.mov(kCostBase, frame_field(frame::kCostState)); }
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
    void since_in_cost_value(uint32_t increments);

    // A call of the model, which keeps the guest's registers. Those of a miss are in the cold section.
    struct CostCall {
        asmjit::Label entry{};
        asmjit::Label resume{};
        ModelCall function = nullptr;
        GuestAddress address;
        uint32_t argument = 0;
        PendingHistory history{};
    };
    asmjit::Label add_cost_call(ModelCall function, const GuestAddress& address, uint32_t argument,
                                const asmjit::Label& resume);
    void emit_cost_call(const CostCall& call);
    void call_uncached_literal(const UncachedLiteral& literal);
    void check_fetch_line(const FetchLineCheck& check);
    void check_prefetch(const PrefetchCheck& check);
    void check_cached_literal(uint32_t address, const uint8_t* presence);
    void check_cached_access(uint32_t scale, uint32_t words);
    void charge_store_after_fill(const GuestAddress& last_word);
    void store_access_kind(const GuestAddress& address, uint32_t other_kind);

    // ---------------------------------------------------------------------- memory
    void plain_register_list(const MemoryAccess& access);
    // The labels: of the fallback, and of the main path after the access.
    std::pair<asmjit::Label, asmjit::Label> add_memory_fallback(const MemoryAccess& access, const Gp& base,
                                                                const Gp& destination);
    void load_bytes(const Gp& destination, const Gp& bytes, const Gp& offset, uint32_t size, uint32_t shift);
    void emit_memory_fallback(const PendingExit& fallback) override;
    bool tries_cached_rom(const PendingExit& fallback) const;
    void emit_cached_rom_load(const PendingExit& fallback, const FallbackDetail& detail,
                              const asmjit::Label& helper_path);

    // ---------------------------------------------------------------------- helpers and exits
    void call_instruction_helper(const HelperCall& helper, uint32_t pc);
    void leave_to_helper_when(CondCode condition, const HelperCall& helper);
    void emit_helper_instead(const PendingExit& exit) override;
    void jump_to_epilogue() { assembler_.jmp(asmjit::imm(shared_epilogue_)); }
    void leave_through_link(uint32_t target_pc, ChainLink* link) override;

    asmjit::Label new_label() override { return assembler_.new_label(); }
    void bind(const asmjit::Label& label) override { assembler_.bind(label); }
    uint32_t note_exit_host_state() override;
    void write_back_for_exit(const PendingExit& exit) override { write_back_pool(spill_states_[exit.host_state]); }
    void write_back_before_leaving() override;

    asmjit::CodeHolder code_;
    Assembler assembler_;
    RecordingErrorHandler errors_;
    asmjit::Section* cold_ = nullptr;  // for what seldom runs (install_split_code)

    CodeMemory* memory_ = nullptr;
    bool patch_links_ = false;  // a chained exit ends in a jmp that the engine patches
    Trampoline trampoline_ = nullptr;
    uint64_t shared_epilogue_ = 0;
    uint64_t shared_dispatch_ = 0;
    uint64_t shared_unchained_ = 0;
    uint64_t shared_store_guest_ = 0;
    uint64_t shared_load_guest_ = 0;
    std::array<uint64_t, kModelCalls.size()> shared_model_calls_{};
    std::array<uint64_t, 6> shared_access_checks_{};  // [store * 3 + log2(size)], of
    std::optional<PlainMemory> checks_for_;
    bool out_of_code_memory_ = false;  // for them

    SpillState spill_;
    SlotSet pinned_;  // the current instruction uses them
    std::array<uint64_t, kSpillPool.size()> last_use_{};
    uint64_t use_clock_ = 0;
    std::vector<SpillState> spill_states_;   // by PendingExit::host_state; a memory fallback's is of
    std::vector<FallbackDetail> fallbacks_;
    std::vector<CostCall> cost_calls_;

    // The flags still say C when nothing has been emitted since.
    struct ConditionFlags {
        size_t offset = 0;
        CondCode when = CondCode::kZ;
    };
    std::optional<ConditionFlags> condition_flags_;

    struct LinkSite {
        ChainLink* link = nullptr;
        asmjit::Label end;  // of the jmp
    };
    std::vector<LinkSite> link_sites_;
};

// ---------------------------------------------------------------------- the frame and the shared code

void X86BlockAssembler::restart_code() {
    code_.reset();
    errors_.clear();
    require_ok(code_.init(asmjit::Environment::host()), "asmjit init");
    // (init() leaves .text the virtual size of the largest block so far, and each would reserve that)
    code_.text_section()->set_virtual_size(0);
    code_.set_error_handler(&errors_);
    require_ok(code_.attach(&assembler_), "asmjit attach");
}

void X86BlockAssembler::install_shared_code(CodeMemory& memory) {
    memory_ = &memory;
    patch_links_ = memory.mapped_twice();
    checks_for_.reset();
    restart_code();

    // The trampoline. (The block's address goes to a register of the pool: rsi is a resident one.)
    const Gp block = kSpillPool[1];
    assembler_.mov(block, kSecondArgument);
    for (const Gp& saved : kCalleeSaved) {
        assembler_.push(saved);
    }
    assembler_.sub(rsp, asmjit::imm(frame::kBytes));
    assembler_.mov(frame_field(frame::kContext), kFirstArgument);
    for (const auto& [in_frame, in_context] : frame::kCopied) {
        assembler_.mov(rax, qword_ptr(kFirstArgument, int32_t(in_context)));
        assembler_.mov(frame_field(in_frame), rax);
    }
    assembler_.mov(kState, qword_ptr(kFirstArgument, offsetof(BlockContext, state)));
    move_guest_registers(false);
    assembler_.jmp(block);

    const asmjit::Label epilogue = assembler_.new_label();
    assembler_.bind(epilogue);
    move_guest_registers(true);
    assembler_.add(rsp, asmjit::imm(frame::kBytes));
    for (auto saved = kCalleeSaved.rbegin(); saved != kCalleeSaved.rend(); ++saved) {
        assembler_.pop(*saved);
    }
    assembler_.ret();

    // Called with a dynamic jump's target in eax: rcx gets the entry of its block, or 0, and then eax Outcome::Jumped.
    // (The jump itself is at each site, for the host's prediction. An odd target is never in the table.)
    const asmjit::Label dispatch = assembler_.new_label();
    const asmjit::Label miss = assembler_.new_label();
    assembler_.bind(dispatch);
    assembler_.test(al, asmjit::imm(1));
    assembler_.jnz(miss);
    assembler_.mov(rcx, frame_field(frame::kJumpTable, kCallDepth));
    assembler_.mov(edx, eax);
    assembler_.shr(edx, asmjit::imm(1));
    assembler_.and_(edx, imm32(kJumpTableEntries - 1));
    assembler_.shl(edx, asmjit::imm(kJumpEntryShift));
    assembler_.add(rcx, rdx);
    assembler_.cmp(dword_ptr(rcx, offsetof(JumpTableEntry, pc)), eax);
    assembler_.jne(miss);
    assembler_.mov(rdx, qword_ptr(rcx, offsetof(JumpTableEntry, required_cycles)));
    assembler_.add(rdx, kCycles);
    assembler_.cmp(rdx, frame_field(frame::kLimit, kCallDepth));
    assembler_.ja(miss);
    assembler_.mov(rcx, qword_ptr(rcx, offsetof(JumpTableEntry, entry)));
    assembler_.ret();
    assembler_.bind(miss);
    assembler_.xor_(ecx, ecx);
    assembler_.mov(eax, asmjit::imm(uint32_t(Outcome::Jumped)));
    assembler_.ret();

    // An exit that does not chain, with its link in rcx.
    const asmjit::Label unchained = assembler_.new_label();
    assembler_.bind(unchained);
    assembler_.mov(rdx, frame_field(frame::kContext));
    assembler_.mov(qword_ptr(rdx, offsetof(BlockContext, unfilled_link)), rcx);
    assembler_.mov(eax, dword_ptr(rcx, offsetof(ChainLink, target_pc)));
    assembler_.mov(dword_ptr(rdx, offsetof(BlockContext, next_pc)), eax);
    assembler_.mov(eax, asmjit::imm(uint32_t(Outcome::Jumped)));
    assembler_.jmp(epilogue);

    // Around a helper. (rax, rcx and rdx stay.)
    const asmjit::Label store_guest = assembler_.new_label();
    const asmjit::Label load_guest = assembler_.new_label();
    assembler_.bind(store_guest);
    move_guest_registers(true);
    assembler_.ret();
    assembler_.bind(load_guest);
    move_guest_registers(false);
    assembler_.ret();

    // The calls of the model: eax the address, rdx the model, rcx the argument and above it the pending history.
    // (Six pushes and the eight bytes align the stack in code that a block called.)
    std::array<asmjit::Label, kModelCalls.size()> model_calls;
    for (size_t call = 0; call < kModelCalls.size(); call++) {
        model_calls[call] = assembler_.new_label();
        assembler_.bind(model_calls[call]);
        for (const Gp& saved : kCallerSavedGuest) {
            assembler_.push(saved);
        }
        assembler_.sub(rsp, asmjit::imm(kPushBytes));
        assembler_.mov(kFirstArgument, rdx);
        assembler_.mov(kSecondArgument.r32(), eax);
        assembler_.mov(kThirdArgument, rcx);
        assembler_.shr(rcx, asmjit::imm(32));
        assembler_.mov(rax, address_of(kModelCalls[call]));
        assembler_.call(rax);
        assembler_.add(rsp, asmjit::imm(kPushBytes));
        for (auto saved = kCallerSavedGuest.rbegin(); saved != kCallerSavedGuest.rend(); ++saved) {
            assembler_.pop(*saved);
        }
        assembler_.ret();
    }

    errors_.throw_if_failed("x86-64 shared code");
    const auto installed = install_code(code_, memory);
    if (!installed) {
        throw JitError("no code memory for the x86-64 shared code");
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

void X86BlockAssembler::move_guest_registers(bool to_state) {
    const Mem cycles = qword_ptr(kState, offsetof(CpuState, cycles));
    for (uint32_t slot = 0; slot < kSlotCount; slot++) {
        if (!is_resident(slot)) {
            continue;
        }
        if (to_state) {
            assembler_.mov(slot_home(slot), kResident[slot].r32());
        } else {
            assembler_.mov(kResident[slot].r32(), slot_home(slot));
        }
    }
    if (to_state) {
        assembler_.mov(cycles, kCycles);
    } else {
        assembler_.mov(kCycles, cycles);
    }
}

// Whether a single access is plain, called with its address in eax: aligned, in the plain memory, on a page that allows
// it, and the store barrier down. Then ZF is clear, eax the offset divided by the size, and rdx the memory's bytes. The
// memory's range and page size are constants in the code, which is made when a block comes with another memory.
void X86BlockAssembler::install_access_checks(const PlainMemory& memory) {
    restart_code();
    std::array<asmjit::Label, 6> entries;
    for (uint32_t index = 0; index < entries.size(); index++) {
        const bool store = index >= 3;
        const uint32_t shift = index % 3;
        const asmjit::Label fails = assembler_.new_label();
        entries[index] = assembler_.new_label();
        assembler_.bind(entries[index]);

        // (rotated, a misaligned address is too high)
        assembler_.sub(eax, imm32(memory.base));
        if (shift != 0) {
            assembler_.ror(eax, asmjit::imm(shift));
        }
        assembler_.cmp(eax, imm32(memory.size >> shift));
        assembler_.jae(fails);
        if (store) {
            assembler_.mov(rdx, frame_field(frame::kStoreBarrier, kCallDepth));
            assembler_.cmp(byte_ptr(rdx), asmjit::imm(0));
            assembler_.jne(fails);
        }
        assembler_.mov(edx, eax);
        assembler_.shr(edx, asmjit::imm(memory.page_shift - shift));
        assembler_.mov(rcx, frame_field(frame::kPlainPages, kCallDepth));
        assembler_.test(byte_ptr(rcx, rdx), asmjit::imm(store ? kPlainStore : kPlainLoad));
        assembler_.jz(fails);
        assembler_.mov(rdx, frame_field(frame::kPlainBytes, kCallDepth));
        assembler_.ret();

        assembler_.bind(fails);
        assembler_.xor_(edx, edx);  // (sets ZF)
        assembler_.ret();
    }

    errors_.throw_if_failed("x86-64 access checks");
    const auto installed = install_code(code_, *memory_);
    if (!installed) {
        out_of_code_memory_ = true;
        return;
    }
    const uint64_t base = reinterpret_cast<uint64_t>(*installed);
    std::ranges::transform(entries, shared_access_checks_.begin(),
                           [&](const asmjit::Label& entry) { return base + code_.label_offset(entry.id()); });
    checks_for_ = memory;
}

namespace {

// `site` is a jmp's rel32, which counts from its end.
void patch_jump(CodeMemory& memory, uint32_t* site, const void* target) {
    const int64_t distance = reinterpret_cast<int64_t>(target) - reinterpret_cast<int64_t>(site + 1);
    memory.patch_word(site, uint32_t(int32_t(distance)));
}

}  // namespace

void X86BlockAssembler::patch_link(CodeMemory& memory, const ChainLink& link, NativeBlock entry) {
    if (link.patch_site != nullptr) {
        patch_jump(memory, link.patch_site, reinterpret_cast<const void*>(entry));
    }
}

void X86BlockAssembler::reset_link(CodeMemory& memory, const ChainLink& link) {
    if (link.patch_site != nullptr) {
        patch_jump(memory, link.patch_site, link.unfilled_site);
    }
}

// ---------------------------------------------------------------------- the guest's registers

Gp X86BlockAssembler::register_of(uint32_t slot) const {
    if (is_resident(slot)) {
        return kResident[slot].r32();
    }
    const std::optional<uint32_t> holder = spill_.holder_of(slot);
    return holder ? kSpillPool[*holder].r32() : Gp();
}

Gp X86BlockAssembler::take_pool_register(uint32_t slot) {
    std::optional<uint32_t> chosen = spill_.holder_of(kNoOwner);
    for (uint32_t index = 0; index < kSpillPool.size() && spill_.holder_of(kNoOwner) == std::nullopt; index++) {
        if (!pinned_.test(spill_.owner[index]) && (!chosen || last_use_[index] < last_use_[*chosen])) {
            chosen = index;
        }
    }
    if (!chosen) {
        throw JitError("an instruction uses more registers than the x86-64 spill pool has");
    }

    const uint32_t victim = spill_.owner[*chosen];
    if (victim != kNoOwner) {
        if (spill_.changed.test(victim)) {
            assembler_.mov(slot_home(victim), kSpillPool[*chosen].r32());
        }
        spill_.loaded.reset(victim);
        spill_.changed.reset(victim);
    }
    spill_.owner[*chosen] = slot;
    last_use_[*chosen] = ++use_clock_;
    return kSpillPool[*chosen].r32();
}

Gp X86BlockAssembler::reserve_slot(uint32_t slot) {
    if (is_resident(slot)) {
        return kResident[slot].r32();
    }
    pinned_.set(slot);
    if (const std::optional<uint32_t> holder = spill_.holder_of(slot)) {
        last_use_[*holder] = ++use_clock_;
        return kSpillPool[*holder].r32();
    }
    return take_pool_register(slot);
}

Gp X86BlockAssembler::read_slot(uint32_t slot) {
    const Gp value = reserve_slot(slot);
    if (!is_resident(slot) && !spill_.loaded.test(slot)) {
        assembler_.mov(value, slot_home(slot));
        spill_.loaded.set(slot);
    }
    return value;
}

Gp X86BlockAssembler::modify_slot(uint32_t slot) {
    const Gp value = read_slot(slot);
    note_overwritten(slot);
    return value;
}

Gp X86BlockAssembler::overwrite_slot(uint32_t slot) {
    const Gp value = reserve_slot(slot);
    note_overwritten(slot);
    return value;
}

void X86BlockAssembler::note_overwritten(uint32_t slot) {
    if (!is_resident(slot)) {
        spill_.loaded.set(slot);
        spill_.changed.set(slot);
    }
}

void X86BlockAssembler::drop_from_pool(uint32_t slot) {
    if (const std::optional<uint32_t> holder = spill_.holder_of(slot)) {
        spill_.owner[*holder] = kNoOwner;
        spill_.loaded.reset(slot);
        spill_.changed.reset(slot);
    }
}

void X86BlockAssembler::write_back_pool(const SpillState& state) {
    for (uint32_t index = 0; index < kSpillPool.size(); index++) {
        const uint32_t slot = state.owner[index];
        if (slot != kNoOwner && state.changed.test(slot)) {
            assembler_.mov(slot_home(slot), kSpillPool[index].r32());
        }
    }
}

void X86BlockAssembler::write_back_before_leaving() {
    write_back_pool(spill_);
    spill_.changed.reset();
}

uint32_t X86BlockAssembler::note_exit_host_state() {
    spill_states_.push_back(spill_);
    return uint32_t(spill_states_.size() - 1);
}

// (C's register is 0 or 1 already, so its low byte is enough)
void X86BlockAssembler::set_condition(const Gp& condition, CondCode when) {
    assembler_.set(when, condition.r8());
    condition_flags_ = ConditionFlags{.offset = assembler_.offset(), .when = when};
}

// ---------------------------------------------------------------------- operations

void X86BlockAssembler::alu_register(AluOperation operation, uint32_t rx, uint32_t ry) {
    const Gp source = read_slot(ry);
    const Gp target = modify_slot(rx);
    switch (operation) {
        case AluOperation::Add: assembler_.add(target, source); return;
        case AluOperation::Subtract: assembler_.sub(target, source); return;
        case AluOperation::ReverseSubtract:
            assembler_.mov(eax, source);
            assembler_.sub(eax, target);
            assembler_.mov(target, eax);
            return;
        case AluOperation::And: assembler_.and_(target, source); return;
        case AluOperation::Or: assembler_.or_(target, source); return;
        case AluOperation::AndNot:
            assembler_.mov(eax, source);
            assembler_.not_(eax);
            assembler_.and_(target, eax);
            return;
        case AluOperation::Xor: assembler_.xor_(target, source); return;
        case AluOperation::Multiply: assembler_.imul(target, source); return;
        case AluOperation::MultiplySignedHalfwords:
            assembler_.movsx(eax, target.r16());
            assembler_.movsx(edx, source.r16());
            assembler_.imul(eax, edx);
            assembler_.mov(target, eax);
            return;
        case AluOperation::AddHalfwordIndex: assembler_.lea(target, ptr(target.r64(), source.r64(), 1)); return;
        case AluOperation::AddWordIndex: assembler_.lea(target, ptr(target.r64(), source.r64(), 2)); return;
    }
}

void X86BlockAssembler::alu_immediate(AluOperation operation, uint32_t rx, uint32_t immediate) {
    const Gp target = modify_slot(rx);
    switch (operation) {
        case AluOperation::Add: assembler_.add(target, imm32(immediate)); return;
        case AluOperation::Subtract: assembler_.sub(target, imm32(immediate)); return;
        case AluOperation::ReverseSubtract:
            assembler_.neg(target);
            assembler_.add(target, imm32(immediate));
            return;
        case AluOperation::And: assembler_.and_(target, imm32(immediate)); return;
        case AluOperation::Or: assembler_.or_(target, imm32(immediate)); return;
        case AluOperation::AndNot:
        case AluOperation::Xor:
        case AluOperation::Multiply:
        case AluOperation::MultiplySignedHalfwords:
        case AluOperation::AddHalfwordIndex:
        case AluOperation::AddWordIndex: break;
    }
    throw JitError("no immediate form of this operation");
}

void X86BlockAssembler::unary(UnaryOperation operation, uint32_t rx) {
    const Gp target = modify_slot(rx);
    switch (operation) {
        case UnaryOperation::Complement: assembler_.not_(target); return;
        case UnaryOperation::AbsoluteValue:
            // (the lowest number is its own negation)
            assembler_.mov(eax, target);
            assembler_.neg(eax);
            assembler_.cmov(CondCode::kNS, target, eax);
            return;
        case UnaryOperation::ZeroExtendByte: assembler_.movzx(target, target.r8()); return;
        case UnaryOperation::ZeroExtendHalfword: assembler_.movzx(target, target.r16()); return;
        case UnaryOperation::SignExtendByte: assembler_.movsx(target, target.r8()); return;
        case UnaryOperation::SignExtendHalfword: assembler_.movsx(target, target.r16()); return;
        case UnaryOperation::LeadingZeros:
            // 31 less the highest set bit's number, which is -1 for 0
            assembler_.bsr(eax, target);
            assembler_.mov(edx, asmjit::imm(-1));
            assembler_.cmov(CondCode::kZ, eax, edx);
            assembler_.mov(target, asmjit::imm(31));
            assembler_.sub(target, eax);
            return;
    }
}

void X86BlockAssembler::shift_immediate(ShiftOperation operation, uint32_t rx, uint32_t count) {
    const Gp target = modify_slot(rx);
    switch (operation) {
        case ShiftOperation::Left: assembler_.shl(target, asmjit::imm(count)); return;
        case ShiftOperation::RightLogical: assembler_.shr(target, asmjit::imm(count)); return;
        case ShiftOperation::RightArithmetic: assembler_.sar(target, asmjit::imm(count)); return;
        case ShiftOperation::RotateLeft: assembler_.rol(target, asmjit::imm(count)); return;
    }
}

// The host takes five bits of the count and the guest six: 32 and more shift everything out.
void X86BlockAssembler::shift_by_register(ShiftOperation operation, uint32_t rx, uint32_t ry) {
    const Gp count = read_slot(ry);
    const Gp target = modify_slot(rx);
    assembler_.mov(ecx, count);
    assembler_.and_(ecx, asmjit::imm(63));
    switch (operation) {
        case ShiftOperation::Left:
        case ShiftOperation::RightLogical:
            assembler_.xor_(edx, edx);
            if (operation == ShiftOperation::Left) {
                assembler_.shl(target, cl);
            } else {
                assembler_.shr(target, cl);
            }
            assembler_.cmp(ecx, asmjit::imm(31));
            assembler_.cmov(CondCode::kA, target, edx);
            return;
        case ShiftOperation::RightArithmetic:
            assembler_.mov(edx, asmjit::imm(31));
            assembler_.cmp(ecx, edx);
            assembler_.cmov(CondCode::kA, ecx, edx);
            assembler_.sar(target, cl);
            return;
        case ShiftOperation::RotateLeft: break;
    }
    throw JitError("no rotate by a register");
}

void X86BlockAssembler::shift_through_carry(CarryShiftOperation operation, uint32_t rx) {
    const Gp target = modify_slot(rx);
    if (operation == CarryShiftOperation::RotateRightThroughCarry) {
        const Gp condition = modify_slot(kConditionSlot);
        assembler_.bt(condition, asmjit::imm(0));
        assembler_.rcr(target, asmjit::imm(1));
        set_condition(condition, CondCode::kC);
        return;
    }

    const Gp condition = overwrite_slot(kConditionSlot);
    assembler_.mov(condition, target);
    switch (operation) {
        case CarryShiftOperation::LeftIntoCarry:
            assembler_.shr(condition, asmjit::imm(31));
            assembler_.shl(target, asmjit::imm(1));
            return;
        case CarryShiftOperation::RightLogicalIntoCarry:
            assembler_.and_(condition, asmjit::imm(1));
            assembler_.shr(target, asmjit::imm(1));
            return;
        case CarryShiftOperation::RightArithmeticIntoCarry:
            assembler_.and_(condition, asmjit::imm(1));
            assembler_.sar(target, asmjit::imm(1));
            return;
        case CarryShiftOperation::RotateRightThroughCarry: return;
    }
}

// The host's carry is C for an addition, and the other way round for a subtraction.
void X86BlockAssembler::carry_arithmetic(CarryArithmetic operation, uint32_t rx, uint32_t ry) {
    const Gp source = read_slot(ry);
    const Gp target = modify_slot(rx);
    const Gp condition = modify_slot(kConditionSlot);
    assembler_.bt(condition, asmjit::imm(0));
    switch (operation) {
        case CarryArithmetic::AddWithCarry:
            assembler_.adc(target, source);
            set_condition(condition, CondCode::kC);
            return;
        case CarryArithmetic::SubtractWithBorrow:
            assembler_.cmc();
            assembler_.sbb(target, source);
            set_condition(condition, CondCode::kNC);
            return;
    }
}

void X86BlockAssembler::compare_registers(Comparison comparison, uint32_t rx, uint32_t ry) {
    const Gp left = read_slot(rx);
    const Gp right = read_slot(ry);
    const Gp condition = overwrite_slot(kConditionSlot);
    switch (comparison) {
        case Comparison::HigherOrSame:
            assembler_.cmp(left, right);
            set_condition(condition, CondCode::kAE);
            return;
        case Comparison::LessSigned:
            assembler_.cmp(left, right);
            set_condition(condition, CondCode::kL);
            return;
        case Comparison::NotEqual:
            assembler_.cmp(left, right);
            set_condition(condition, CondCode::kNE);
            return;
        case Comparison::SharesSetBit:
            assembler_.test(left, right);
            set_condition(condition, CondCode::kNE);
            return;
        case Comparison::BitSet: break;
    }
    throw JitError("no register form of this comparison");
}

void X86BlockAssembler::compare_immediate(Comparison comparison, uint32_t rx, uint32_t immediate) {
    const Gp value = read_slot(rx);
    const Gp condition = overwrite_slot(kConditionSlot);
    switch (comparison) {
        case Comparison::HigherOrSame:
            assembler_.cmp(value, imm32(immediate));
            set_condition(condition, CondCode::kAE);
            return;
        case Comparison::LessSigned:
            assembler_.cmp(value, imm32(immediate));
            set_condition(condition, CondCode::kL);
            return;
        case Comparison::NotEqual:
            assembler_.cmp(value, imm32(immediate));
            set_condition(condition, CondCode::kNE);
            return;
        case Comparison::BitSet:
            assembler_.bt(value, asmjit::imm(immediate));
            set_condition(condition, CondCode::kC);
            return;
        case Comparison::SharesSetBit: break;
    }
    throw JitError("no immediate form of this comparison");
}

// v has a zero byte exactly if (v - 0x01010101) & ~v & 0x80808080 is not 0.
void X86BlockAssembler::test_no_zero_byte(uint32_t rx) {
    const Gp value = read_slot(rx);
    const Gp condition = overwrite_slot(kConditionSlot);
    assembler_.lea(eax, ptr(value.r64(), -0x01010101));
    assembler_.mov(edx, value);
    assembler_.not_(edx);
    assembler_.and_(eax, edx);
    assembler_.test(eax, imm32(0x80808080));
    set_condition(condition, CondCode::kE);
}

// (on the result: the subtraction's own flags compare the value before with 1)
void X86BlockAssembler::decrement_and_test(DecrementTest test, uint32_t rx) {
    const Gp target = modify_slot(rx);
    const Gp condition = overwrite_slot(kConditionSlot);
    assembler_.sub(target, asmjit::imm(1));
    assembler_.test(target, target);
    switch (test) {
        case DecrementTest::NotZero: set_condition(condition, CondCode::kNE); return;
        case DecrementTest::Positive: set_condition(condition, CondCode::kG); return;
        case DecrementTest::Negative: set_condition(condition, CondCode::kL); return;
    }
}

void X86BlockAssembler::conditional_update(ConditionalUpdate update, uint32_t rx, uint32_t ry) {
    const Gp condition = read_slot(kConditionSlot);
    Gp value = eax;
    CondCode when = CondCode::kNZ;
    switch (update) {
        case ConditionalUpdate::MoveIfClear: when = CondCode::kZ; [[fallthrough]];
        case ConditionalUpdate::MoveIfSet: value = read_slot(ry); break;
        case ConditionalUpdate::ClearIfClear: when = CondCode::kZ; [[fallthrough]];
        case ConditionalUpdate::ClearIfSet: assembler_.xor_(eax, eax); break;
        case ConditionalUpdate::IncrementIfClear: when = CondCode::kZ; [[fallthrough]];
        case ConditionalUpdate::IncrementIfSet: assembler_.lea(eax, ptr(read_slot(rx).r64(), 1)); break;
        case ConditionalUpdate::DecrementIfClear: when = CondCode::kZ; [[fallthrough]];
        case ConditionalUpdate::DecrementIfSet: assembler_.lea(eax, ptr(read_slot(rx).r64(), -1)); break;
    }
    const Gp target = modify_slot(rx);
    assembler_.test(condition, condition);
    assembler_.cmov(when, target, value);
}

void X86BlockAssembler::move_condition(uint32_t rx, bool inverted) {
    const Gp condition = read_slot(kConditionSlot);
    const Gp target = overwrite_slot(rx);
    assembler_.mov(target, condition);
    if (inverted) {
        assembler_.xor_(target, asmjit::imm(1));
    }
}

void X86BlockAssembler::move_register(uint32_t rx, uint32_t ry) {
    const Gp source = read_slot(ry);
    if (!register_of(rx).is_valid()) {
        assembler_.mov(slot_home(rx), source);
        return;
    }
    assembler_.mov(overwrite_slot(rx), source);
}

void X86BlockAssembler::move_constant(uint32_t rx, uint32_t value) {
    if (!register_of(rx).is_valid()) {
        assembler_.mov(slot_home(rx), imm32(value));
        return;
    }
    assembler_.mov(overwrite_slot(rx), imm32(value));
}

void X86BlockAssembler::generate_bit_from_register(uint32_t rx, uint32_t ry) {
    const Gp index = read_slot(ry);
    const Gp target = overwrite_slot(rx);
    assembler_.mov(ecx, index);
    assembler_.mov(eax, asmjit::imm(1));
    assembler_.shl(eax, cl);
    assembler_.xor_(edx, edx);
    assembler_.test(ecx, asmjit::imm(32));
    assembler_.cmov(CondCode::kNZ, eax, edx);
    assembler_.mov(target, eax);
}

void X86BlockAssembler::extract_byte(uint32_t ry, uint32_t byte_index) {
    const Gp source = read_slot(ry);
    const Gp result = overwrite_slot(1);
    const Gp condition = overwrite_slot(kConditionSlot);
    assembler_.mov(eax, source);
    if (byte_index < 3) {
        assembler_.shr(eax, asmjit::imm(8 * (3 - byte_index)));
    }
    assembler_.movzx(eax, al);
    assembler_.mov(result, eax);
    assembler_.test(eax, eax);
    set_condition(condition, CondCode::kNE);
}

void X86BlockAssembler::load_literal(uint32_t rx, const uint8_t* literal) {
    const Gp target = overwrite_slot(rx);
    assembler_.mov(rax, address_of(literal));
    assembler_.mov(target, dword_ptr(rax));
    assembler_.bswap(target);
    charge_dynamic_pair(true);
}

// ---------------------------------------------------------------------- memory

// Every branch to the fallback comes before anything has changed, so that the helper starts the instruction afresh.
void X86BlockAssembler::plain_memory_access(const MemoryAccess& access) {
    if (access.word_count != 0) {
        plain_register_list(access);
        return;
    }

    const Gp base = read_slot(access.base_register);
    const Gp data = access.store ? read_slot(access.data_register) : reserve_slot(access.data_register);
    charge_dynamic_cost();
    const auto [fallback, resume] = add_memory_fallback(access, base, access.store ? Gp() : data);

    const uint32_t shift = uint32_t(std::countr_zero(access.size));
    assembler_.lea(eax, ptr(base.r64(), int32_t(access.displacement)));
    assembler_.call(asmjit::imm(shared_access_checks_[(access.store ? 3 : 0) + shift]));
    assembler_.jz(fallback);

    if (!access.store) {
        load_bytes(data, rdx, rax, access.size, shift);
        note_overwritten(access.data_register);
    } else if (access.size == 1) {
        assembler_.mov(byte_ptr(rdx, rax), data.r8());
    } else {
        assembler_.mov(ecx, data);
        if (access.size == 2) {
            assembler_.rol(cx, asmjit::imm(8));
            assembler_.mov(word_ptr(rdx, rax, shift), cx);
        } else {
            assembler_.bswap(ecx);
            assembler_.mov(dword_ptr(rdx, rax, shift), ecx);
        }
    }

    check_cached_access(access.size, 0);
    charge_dynamic_pair(false);
    assembler_.bind(resume);
}

void X86BlockAssembler::load_bytes(const Gp& destination, const Gp& bytes, const Gp& offset, uint32_t size,
                                   uint32_t shift) {
    if (size == 1) {
        assembler_.movzx(destination, byte_ptr(bytes, offset));
    } else if (size == 2) {
        assembler_.movzx(destination, word_ptr(bytes, offset, shift));
        assembler_.rol(destination.r16(), asmjit::imm(8));
    } else {
        assembler_.mov(destination, dword_ptr(bytes, offset, shift));
        assembler_.bswap(destination);
    }
}

// Native if all its words are plain. (The translator lets only a list through that fits in the plain memory.)
void X86BlockAssembler::plain_register_list(const MemoryAccess& access) {
    const PlainMemory& memory = *progress_.plan.plain_memory;
    const uint32_t bytes = access.word_count * 4;
    const Gp base = read_slot(access.base_register);
    const auto [fallback, resume] = add_memory_fallback(access, base, Gp());

    assembler_.test(base, asmjit::imm(3));
    assembler_.jnz(fallback);
    assembler_.mov(ecx, base);
    assembler_.sub(ecx, imm32(memory.base));
    assembler_.cmp(ecx, imm32(memory.size - bytes));
    assembler_.ja(fallback);

    // Each page it touches.
    assembler_.mov(rdx, frame_field(frame::kPlainPages));
    const auto check_page_at = [&](uint32_t byte) {
        assembler_.lea(eax, ptr(rcx, int32_t(byte)));
        assembler_.shr(eax, asmjit::imm(memory.page_shift));
        assembler_.test(byte_ptr(rdx, rax), asmjit::imm(access.store ? kPlainStore : kPlainLoad));
        assembler_.jz(fallback);
    };
    for (uint32_t byte = 0; byte < bytes; byte += uint32_t{1} << memory.page_shift) {
        check_page_at(byte);
    }
    check_page_at(bytes - 1);
    if (access.store) {
        assembler_.mov(rdx, frame_field(frame::kStoreBarrier));
        assembler_.cmp(byte_ptr(rdx), asmjit::imm(0));
        assembler_.jne(fallback);
    }

    // (what it costs leaves only eax alone)
    assembler_.mov(eax, ecx);
    charge_dynamic_cost();
    assembler_.mov(ecx, eax);
    assembler_.mov(rdx, frame_field(frame::kPlainBytes));
    assembler_.add(rdx, rcx);
    for (uint32_t word = 0; word < access.word_count; word++) {
        const uint32_t slot = access.data_register + word;
        const Mem at = dword_ptr(rdx, int32_t(word * 4));
        const Gp held = register_of(slot);
        if (access.store) {
            if (held.is_valid()) {
                assembler_.mov(eax, held);
            } else {
                assembler_.mov(eax, slot_home(slot));
            }
            assembler_.bswap(eax);
            assembler_.mov(at, eax);
        } else if (is_resident(slot)) {
            assembler_.mov(held, at);
            assembler_.bswap(held);
        } else {
            drop_from_pool(slot);
            assembler_.mov(eax, at);
            assembler_.bswap(eax);
            assembler_.mov(slot_home(slot), eax);
        }
    }

    assembler_.mov(eax, ecx);
    check_cached_access(1, access.word_count);
    assembler_.bind(resume);
}

std::pair<asmjit::Label, asmjit::Label> X86BlockAssembler::add_memory_fallback(const MemoryAccess& access,
                                                                              const Gp& base, const Gp& destination) {
    PendingExit fallback = make_memory_fallback(access);
    fallback.host_state = uint32_t(fallbacks_.size());
    fallbacks_.push_back(
        {.pool = spill_, .base = base, .displacement = access.displacement, .destination = destination});
    const std::pair labels = {fallback.label, fallback.resume};
    progress_.exits.push_back(std::move(fallback));
    return labels;
}

// The helper makes the access, and the next instruction starts another block: this one goes on with what it knew of the
// page buffers, which the helper may have changed.
void X86BlockAssembler::emit_memory_fallback(const PendingExit& fallback) {
    const FallbackDetail& detail = fallbacks_[fallback.host_state];
    assembler_.bind(fallback.label);
    if (tries_cached_rom(fallback)) {
        const asmjit::Label helper_path = assembler_.new_label();
        emit_cached_rom_load(fallback, detail, helper_path);
        assembler_.bind(helper_path);
    }

    write_back_pool(detail.pool);
    store_history(fallback.history, kAll);
    apply_cost_update(
        cost_update(fallback.totals_in_memory, fallback.totals, fallback.lines_in_memory, fallback.lines));
    call_instruction_helper(fallback.helper, progress_.pc_of(fallback.instruction_index));
    assembler_.test(kResult, kResult);
    assembler_.jnz(asmjit::imm(shared_epilogue_));
    leave_through_link(fallback.target_pc, fallback.link);
}

// With the cache on a load from the flash costs what one from the RAM does but for its line, so that the main path can
// go on after it.
bool X86BlockAssembler::tries_cached_rom(const PendingExit& fallback) const {
    const PlainMemory& memory = *progress_.plan.plain_memory;
    return fallback.load_size != 0 && memory.rom_size != 0 && fallback.cached_access == CachedAccess::Load &&
           progress_.plan.cache_mode.enabled && memory.rom_base < progress_.plan.cost_model->cfg.flash_end;
}

void X86BlockAssembler::emit_cached_rom_load(const PendingExit& fallback, const FallbackDetail& detail,
                                             const asmjit::Label& helper_path) {
    const PlainMemory& memory = *progress_.plan.plain_memory;
    const CostModel& model = *progress_.plan.cost_model;

    assembler_.lea(eax, ptr(detail.base.r64(), int32_t(detail.displacement)));
    if (fallback.load_size > 1) {
        assembler_.test(eax, asmjit::imm(fallback.load_size - 1));
        assembler_.jnz(helper_path);
    }
    assembler_.mov(ecx, eax);
    assembler_.sub(ecx, imm32(memory.rom_base));
    assembler_.cmp(ecx, imm32(memory.rom_size));
    assembler_.jae(helper_path);
    // (the model's flash can end before the memory does)
    if (uint64_t{memory.rom_base} + memory.rom_size > model.cfg.flash_end) {
        assembler_.cmp(eax, imm32(model.cfg.flash_end));
        assembler_.jae(helper_path);
    }
    assembler_.mov(edx, ecx);
    assembler_.shr(edx, asmjit::imm(memory.page_shift));
    assembler_.add(rdx, frame_field(frame::kRomPages));
    assembler_.test(byte_ptr(rdx), asmjit::imm(kPlainLoad));
    assembler_.jz(helper_path);
    assembler_.mov(rdx, frame_field(frame::kRomBytes));
    load_bytes(detail.destination, rdx, rcx, fallback.load_size, 0);

    // As check_cached_access().
    const asmjit::Label miss = assembler_.new_label();
    const asmjit::Label done = assembler_.new_label();
    assembler_.mov(ecx, eax);
    assembler_.shr(ecx, asmjit::imm(cache::kLineShift));
    assembler_.mov(rdx, address_of(model.flash_presence()));
    assembler_.movzx(ecx, byte_ptr(rdx, rcx));
    load_cost_base();
    assembler_.test(cost_word(kCostDataWaysOffset), ecx);
    assembler_.jz(miss);
    store_access_kind({.from_eax = true}, 0);
    assembler_.jmp(done);
    assembler_.bind(miss);
    emit_cost_call({.function = &call_with_since<&CostModel::jit_cacheable_load>,
                    .address = {.from_eax = true},
                    .history = fallback.history});
    assembler_.bind(done);

    // As charge_dynamic_pair().
    if (fallback.dynamic_pair) {
        store_history(fallback.history, kPair);
        load_cost_base();
        assembler_.mov(ecx, cost_word(kCostPairOffset));
        assembler_.and_(ecx, asmjit::imm(1));
        assembler_.sub(kCycles, rcx);
        assembler_.xor_(ecx, asmjit::imm(1));
        assembler_.mov(cost_word(kCostPairOffset), ecx);
    }
    assembler_.jmp(fallback.resume);
}

// (PSR's bits but C and the register file change only in helpers, so CpuState has them)
void X86BlockAssembler::read_control_register(const ControlRegisterMove& move) {
    const bool status = move.number == control::kPsr;
    const Gp condition = status ? read_slot(kConditionSlot) : Gp();
    assembler_.test(dword_ptr(kState, offsetof(CpuState, psr)), imm32(psr::kS));
    leave_to_helper_when(CondCode::kZero, move.helper);
    charge_dynamic_cost();
    if (!status) {
        assembler_.mov(overwrite_slot(move.rx), control_home(move.number));
        return;
    }
    // CpuState::read_psr
    static_assert(psr::kC == 1 && psr::kAf == 2);
    assembler_.mov(eax, dword_ptr(kState, offsetof(CpuState, psr)));
    assembler_.and_(eax, imm32(~(psr::kC | psr::kAf)));
    assembler_.mov(edx, dword_ptr(kState, offsetof(CpuState, af)));
    assembler_.lea(eax, ptr(rax, rdx, 1));
    assembler_.or_(eax, condition);
    assembler_.mov(overwrite_slot(move.rx), eax);
}

void X86BlockAssembler::write_control_register(const ControlRegisterMove& move) {
    const Gp value = read_slot(move.rx);
    assembler_.test(dword_ptr(kState, offsetof(CpuState, psr)), imm32(psr::kS));
    leave_to_helper_when(CondCode::kZero, move.helper);
    charge_dynamic_cost();
    assembler_.mov(control_home(move.number), value);
}

// ---------------------------------------------------------------------- changes of flow

void X86BlockAssembler::branch(bool if_set, uint32_t target) {
    const Gp condition = read_slot(kConditionSlot);
    const asmjit::Label taken = add_jump_exit(target).label;
    if (condition_flags_ && condition_flags_->offset == assembler_.offset()) {
        assembler_.j(if_set ? condition_flags_->when : negate_cond(condition_flags_->when), taken);
        return;
    }
    assembler_.test(condition, condition);
    assembler_.j(if_set ? CondCode::kNZ : CondCode::kZ, taken);
}

void X86BlockAssembler::jump(uint32_t target) {
    if (progress_.charge.taken_by_seq.dynamic) {
        store_pending_history(kSeq);
    }
    charge_by_seq(progress_.charge.taken_by_seq);
    reset_history_if_taken();
    leave_for(target);
}

// (the target in eax and next_pc before r15 gets the return address: jsr r15 goes to what it was)
void X86BlockAssembler::dynamic_jump(const DynamicJump& jump) {
    if (jump.target_register) {
        const Gp held = register_of(*jump.target_register);
        if (held.is_valid()) {
            assembler_.mov(eax, read_slot(*jump.target_register));
        } else {
            assembler_.mov(eax, slot_home(*jump.target_register));
        }
        assembler_.and_(eax, asmjit::imm(-2));  // (jmp and jsr take it as even)
    } else {
        assembler_.mov(rcx, address_of(jump.target_literal));
        assembler_.mov(eax, dword_ptr(rcx));
        assembler_.bswap(eax);
    }
    assembler_.mov(rdx, frame_field(frame::kContext));
    assembler_.mov(dword_ptr(rdx, offsetof(BlockContext, next_pc)), eax);

    charge_dynamic_cost();
    // With the code uncached the cost of jmp and jsr depends on the target.
    if (!progress_.plan.cache_mode.code_cached && jump.target_register) {
        const asmjit::Label resume = assembler_.new_label();
        assembler_.jmp(add_cost_call(&call_jump, {.from_eax = true}, progress_.pc(), resume));
        assembler_.bind(resume);
        assembler_.mov(rdx, frame_field(frame::kContext));
        assembler_.mov(eax, dword_ptr(rdx, offsetof(BlockContext, next_pc)));
    }
    reset_history_if_taken();
    store_pending_history(kAll);
    if (jump.return_address) {
        move_constant(kLinkRegister, *jump.return_address);
    }
    write_back_before_leaving();
    apply_cost_update(progress_.catch_up(progress_.accounted, progress_.lines));

    if (jump.target_literal != nullptr) {
        const asmjit::Label changed = assembler_.new_label();
        assembler_.cmp(eax, imm32(jump.expected_target));
        assembler_.jne(changed);
        leave_through_link(jump.expected_target, progress_.allocate_chain_link());
        assembler_.bind(changed);
    }
    assembler_.call(asmjit::imm(shared_dispatch_));
    assembler_.test(rcx, rcx);
    assembler_.jz(asmjit::imm(shared_epilogue_));
    assembler_.jmp(rcx);
}

// ---------------------------------------------------------------------- helpers and exits

void X86BlockAssembler::leave_to_helper_when(CondCode condition, const HelperCall& helper) {
    assembler_.j(condition, add_helper_instead(helper).label);
}

void X86BlockAssembler::helper_when_cost_word_equals(const CostWordGuard& guard) {
    load_cost_base();
    assembler_.cmp(cost_word(guard.offset), imm32(guard.value));
    leave_to_helper_when(CondCode::kEqual, guard.helper);
}

void X86BlockAssembler::emit_helper_instead(const PendingExit& exit) {
    const uint32_t pc = progress_.pc_of(exit.instruction_index);
    assembler_.bind(exit.label);
    write_back_for_exit(exit);
    store_history(exit.history, kAll);
    // (a helper that jumps sets it again)
    assembler_.mov(rdx, frame_field(frame::kContext));
    assembler_.mov(dword_ptr(rdx, offsetof(BlockContext, next_pc)), imm32(pc + kInstructionSize));
    apply_cost_update(cost_update(exit.totals_in_memory, exit.totals, exit.lines_in_memory, exit.lines));
    call_instruction_helper(exit.helper, pc);
    jump_to_epilogue();
}

void X86BlockAssembler::run_instruction_helper(const HelperCall& helper) {
    write_back_before_leaving();
    apply_cost_update(progress_.catch_up(progress_.totals_for_helper(), progress_.lines_before));
    call_instruction_helper(helper, progress_.pc());
    assembler_.test(kResult, kResult);
    assembler_.jnz(asmjit::imm(shared_epilogue_));
    spill_ = SpillState{};
    progress_.forget_after_helper();
}

void X86BlockAssembler::call_instruction_helper(const HelperCall& helper, uint32_t pc) {
    assembler_.call(asmjit::imm(shared_store_guest_));
    assembler_.mov(kFirstArgument, frame_field(frame::kContext));
    assembler_.mov(kSecondArgument, asmjit::imm(helper.insn_bits));
    assembler_.mov(kThirdArgument.r32(), imm32(pc));
    assembler_.mov(rax, address_of(helper.function));
    assembler_.call(rax);
    assembler_.call(asmjit::imm(shared_load_guest_));
}

// What the engine checks before it runs a block, so that a chained run ends where one through the engine does.
void X86BlockAssembler::leave_through_link(uint32_t target_pc, ChainLink* link) {
    if (link == nullptr) {
        return;
    }
    link->target_pc = target_pc;
    link->entry = unchained_entry();
    assembler_.mov(rcx, address_of(link));
    assembler_.mov(rax, qword_ptr(rcx, offsetof(ChainLink, required_cycles)));
    assembler_.add(rax, kCycles);
    assembler_.cmp(rax, frame_field(frame::kLimit));
    assembler_.ja(asmjit::imm(shared_unchained_));
    if (!patch_links_) {
        assembler_.jmp(qword_ptr(rcx, offsetof(ChainLink, entry)));
        return;
    }
    assembler_.long_().jmp(asmjit::imm(shared_unchained_));
    const LinkSite site{.link = link, .end = assembler_.new_label()};
    assembler_.bind(site.end);
    link_sites_.push_back(site);
}

// ---------------------------------------------------------------------- what it costs

void X86BlockAssembler::advance_cycles(int64_t amount) {
    if (amount > 0) {
        assembler_.add(kCycles, asmjit::imm(amount));
    } else if (amount < 0) {
        assembler_.sub(kCycles, asmjit::imm(-amount));
    }
}

void X86BlockAssembler::apply_cost_update(const CostUpdate& update) {
    advance_cycles(update.cycles);
    if (update.additions.empty() && update.line_stores.empty()) {
        return;
    }
    load_cost_base();
    for (const CostUpdate::Addition& addition : update.additions) {
        assembler_.add(qword_ptr(kCostBase, addition.offset), asmjit::imm(addition.amount));
    }
    for (const CostUpdate::LineStore& store : update.line_stores) {
        assembler_.mov(cost_word(store.offset), imm32(store.line));
    }
}

void X86BlockAssembler::store_cost_word(uint32_t value, int32_t offset) {
    load_cost_base();
    assembler_.mov(cost_word(offset), imm32(value));
}

void X86BlockAssembler::charge_dynamic_cost() {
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

void X86BlockAssembler::check_page_buffer(const PageBufferCheck& check) {
    PendingExit miss;
    miss.kind = PendingExit::Kind::PageBufferMiss;
    miss.label = assembler_.new_label();
    miss.resume = assembler_.new_label();
    miss.check = check;
    load_cost_base();
    assembler_.cmp(cost_word(buffer_line_offset(check.buffer)), imm32(check.line));
    assembler_.jne(miss.label);
    assembler_.bind(miss.resume);
    progress_.exits.push_back(std::move(miss));
    progress_.note_checked(check);
}

void X86BlockAssembler::emit_page_buffer_miss(const PendingExit& miss) {
    const PageBufferCheck& check = miss.check;
    assembler_.bind(miss.label);
    store_cost_word(check.line, buffer_line_offset(check.buffer));
    if (check.fetch && progress_.plan.cost_model->cfg.uncached_fold) {
        emit_fetch_miss_wait(check);
    } else {
        advance_cycles(check.wait_cycles);
        assembler_.add(qword_ptr(kCostBase, check.fetch ? kCostFetchOffPageOffset : kCostDataOffPageOffset),
                       asmjit::imm(1));
    }
    assembler_.jmp(miss.resume);
}

// CostModel::uncached_fetch_miss. (A memory access's list has its offset in eax.)
void X86BlockAssembler::emit_fetch_miss_wait(const PageBufferCheck& check) {
    const asmjit::Label counted = assembler_.new_label();
    const asmjit::Label full = assembler_.new_label();
    const asmjit::Label done = assembler_.new_label();

    // nothing in the two lines of a loop that folds
    assembler_.cmp(cost_word(kCostLoopLineOffset), asmjit::imm(0));
    assembler_.je(counted);
    assembler_.cmp(cost_word(kCostLoopLineOffset), imm32(check.line + 1));
    assembler_.je(done);
    assembler_.cmp(cost_word(kCostLoopLineOffset), imm32(check.line));
    assembler_.je(done);

    // the wait, less what a mult in the line before overlapped
    assembler_.bind(counted);
    assembler_.add(qword_ptr(kCostBase, kCostFetchOffPageOffset), asmjit::imm(1));
    assembler_.cmp(cost_word(kCostOverlapLineOffset), imm32(check.line - 1));
    assembler_.jne(full);
    assembler_.mov(ecx, cost_word(kCostOverlapOffset));
    assembler_.sub(kCycles, rcx);
    assembler_.mov(cost_word(kCostOverlapOffset), asmjit::imm(0));
    assembler_.bind(full);
    advance_cycles(check.wait_cycles);
    assembler_.bind(done);
}

// CostModel::multiply_extra
void X86BlockAssembler::charge_multiplier(const MultiplierCycles& multiplier) {
    const Gp value = read_slot(multiplier.multiplier_register);
    assembler_.mov(ecx, value);
    assembler_.add(ecx, asmjit::imm(0x8000));
    assembler_.xor_(edx, edx);
    assembler_.cmp(ecx, asmjit::imm(0xFFFF));
    assembler_.seta(dl);
    assembler_.add(kCycles, rdx);
    if (multiplier.overlap_pc) {
        const asmjit::Label resume = assembler_.new_label();
        assembler_.test(edx, edx);
        assembler_.jnz(add_cost_call(&call_without_history<&CostModel::jit_earn_overlap>,
                                     {.constant = *multiplier.overlap_pc}, 1, resume));
        assembler_.bind(resume);
    }
}

// ---------------------------------------------------------------------- the history

void X86BlockAssembler::charge_when_seq_not_zero(uint32_t cycles) {
    store_pending_history(kSeq);
    load_cost_base();
    assembler_.xor_(ecx, ecx);
    assembler_.cmp(cost_word(kCostSeqOffset), asmjit::imm(0));
    assembler_.setne(cl);
    assembler_.imul(ecx, ecx, imm32(cycles));
    assembler_.add(kCycles, rcx);
}

void X86BlockAssembler::store_history(const PendingHistory& history, uint8_t parts) {
    constexpr int8_t kNone = PendingHistory::kNone;
    if ((parts & kSeq) != 0 && history.seq != kNone) {
        store_cost_word(uint32_t(history.seq), kCostSeqOffset);
    } else if ((parts & kSeq) != 0 && history.seq_increments != 0) {
        const asmjit::Label stored = assembler_.new_label();
        load_cost_base();
        assembler_.mov(ecx, cost_word(kCostSeqOffset));
        assembler_.add(ecx, asmjit::imm(history.seq_increments));
        assembler_.cmp(ecx, imm32(CostModel::kSeqCap));
        assembler_.jbe(stored);
        assembler_.mov(ecx, imm32(CostModel::kSeqCap));
        assembler_.bind(stored);
        assembler_.mov(cost_word(kCostSeqOffset), ecx);
    }
    if ((parts & kSince) != 0 && history.since != kNone) {
        store_cost_word(uint32_t(history.since), kCostSinceOffset);
    } else if ((parts & kSince) != 0 && history.since_increments != 0) {
        since_in_cost_value(history.since_increments);
        assembler_.mov(cost_word(kCostSinceOffset), ecx);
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
}

void X86BlockAssembler::store_pending_history(uint8_t parts) {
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
    }
}

// CostState::since_access so many instructions on (CostModel::since_after), into ecx.
void X86BlockAssembler::since_in_cost_value(uint32_t increments) {
    load_cost_base();
    assembler_.mov(ecx, cost_word(kCostSinceOffset));
    if (increments == 0) {
        return;
    }
    const asmjit::Label below = assembler_.new_label();
    assembler_.add(ecx, imm32(increments));
    assembler_.cmp(ecx, imm32(PendingHistory::kSinceCap));
    assembler_.jbe(below);
    assembler_.mov(ecx, imm32(PendingHistory::kSinceCap));
    assembler_.bind(below);
    assembler_.cmp(ecx, cost_word(kCostSinceOffset));
    assembler_.cmovb(ecx, cost_word(kCostSinceOffset));
}

// On the main path: a change of flow that is always taken.
void X86BlockAssembler::reset_history_if_taken() {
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
void X86BlockAssembler::emit_exit_history(const PendingExit& exit) {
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
void X86BlockAssembler::store_reset_history(bool accessed_data, bool keep_loop_line) {
    store_cost_word(0, kCostSeqOffset);
    if (!progress_.plan.cache_mode.code_cached) {
        if (!keep_loop_line) {
            assembler_.mov(cost_word(kCostLoopLineOffset), asmjit::imm(0));
        }
        return;
    }
    assembler_.mov(cost_word(kCostPairOffset), asmjit::imm(0));
    assembler_.mov(cost_word(kCostBusPhaseOffset), asmjit::imm(0));
    assembler_.mov(cost_word(kCostLrwReadOffset), asmjit::imm(0));
    assembler_.mov(cost_word(kCostBusyFreshOffset), asmjit::imm(0));
    assembler_.mov(cost_word(kCostFetchLineOffset), imm32(CostState::kNoLine));
    assembler_.mov(cost_word(kCostPrevMemOffset), asmjit::imm(accessed_data ? 1 : 0));
    // (the wait that the target pays even if the cache holds it)
    assembler_.mov(ecx, cost_word(kCostFlowHeldOffset));
    assembler_.add(kCycles, rcx);
    assembler_.mov(cost_word(kCostFlowHeldOffset), asmjit::imm(0));
}

void X86BlockAssembler::charge_by_seq(const SeqTable& table) {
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
    load_cost_base();
    for (uint32_t range = table.count - 1; range > 0; range--) {
        from[range] = assembler_.new_label();
        assembler_.cmp(cost_word(kCostSeqOffset), imm32(table.ranges[range].from));
        assembler_.jae(from[range]);
    }
    charge(table.ranges[0]);
    for (uint32_t range = 1; range < table.count; range++) {
        assembler_.jmp(done);
        assembler_.bind(from[range]);
        charge(table.ranges[range]);
    }
    assembler_.bind(done);
}

// CostModel::history's pairs: a load or store saves the cycle if the one before left kPairAccess, an lrw unless it left
// kPairLrw. Each that does not pair leaves its own.
void X86BlockAssembler::charge_dynamic_pair(bool literal) {
    if (!progress_.charge.dynamic_pair) {
        return;
    }
    static_assert(CostModel::kPairAccess == 1 && CostModel::kPairLrw == 2 && CostModel::kPairSaving == 1);
    store_pending_history(kPair);
    load_cost_base();
    assembler_.mov(ecx, cost_word(kCostPairOffset));
    if (literal) {
        assembler_.shr(ecx, asmjit::imm(1));
        assembler_.add(kCycles, rcx);
        advance_cycles(-1);
        assembler_.xor_(ecx, asmjit::imm(1));
        assembler_.shl(ecx, asmjit::imm(1));
    } else {
        assembler_.and_(ecx, asmjit::imm(1));
        assembler_.sub(kCycles, rcx);
        assembler_.xor_(ecx, asmjit::imm(1));
    }
    assembler_.mov(cost_word(kCostPairOffset), ecx);
}

// ---------------------------------------------------------------------- the cache

asmjit::Label X86BlockAssembler::add_cost_call(ModelCall function, const GuestAddress& address, uint32_t argument,
                                               const asmjit::Label& resume) {
    cost_calls_.push_back({.entry = assembler_.new_label(),
                           .resume = resume,
                           .function = function,
                           .address = address,
                           .argument = argument,
                           .history = pending_history_});
    return cost_calls_.back().entry;
}

void X86BlockAssembler::emit_cost_call(const CostCall& call) {
    if (!call.address.from_eax) {
        assembler_.mov(eax, imm32(call.address.constant));
    } else {
        if (call.address.scale > 1) {
            assembler_.shl(eax, asmjit::imm(std::countr_zero(call.address.scale)));
        }
        if (call.address.constant != 0) {
            assembler_.add(eax, imm32(call.address.constant));
        }
    }
    const auto known = std::ranges::find(kModelCalls, call.function);
    if (known == kModelCalls.end()) {
        throw JitError("a call of the cost model without shared code");
    }
    assembler_.mov(rdx, address_of(progress_.plan.cost_model));
    assembler_.mov(rcx, asmjit::imm(call.argument | uint64_t{encode_pending_history(call.history)} << 32));
    assembler_.call(asmjit::imm(shared_model_calls_[size_t(known - kModelCalls.begin())]));
    assembler_.movsxd(rax, eax);
    assembler_.add(kCycles, rax);
}

// (the model reads and changes CostState as the interpreter has it after the instruction's fetch)
void X86BlockAssembler::call_uncached_literal(const UncachedLiteral& literal) {
    apply_cost_update(progress_.catch_up(progress_.accounted, progress_.lines));
    store_pending_history(kAll);
    emit_cost_call({.function = &call_without_history<&CostModel::jit_uncached_literal>,
                    .address = {.constant = literal.address},
                    .argument = literal.argument});
    progress_.forget_after_helper();
}

// CostModel::fetch_line_enter
void X86BlockAssembler::check_fetch_line(const FetchLineCheck& check) {
    const CostConfig& config = progress_.plan.cost_model->cfg;
    const bool prefetches = config.prefetch_places != 0;
    const GuestAddress address{.constant = check.pc};
    const asmjit::Label done = assembler_.new_label();
    load_cost_base();
    if (!check.known_other) {
        assembler_.cmp(cost_word(kCostFetchLineOffset), imm32(check.line));
        assembler_.je(done);
    }
    assembler_.mov(cost_word(kCostFetchLineOffset), imm32(check.line));

    // (the model first places a prefetch that the line before has left)
    if (prefetches) {
        assembler_.cmp(cost_word(kCostPrefetchPendingOffset), imm32(CostState::kNoLine));
        assembler_.jne(add_cost_call(&call_fetch_line, address, check.plan, done));
    }
    if (check.presence != nullptr) {
        assembler_.mov(kCostValue, address_of(check.presence));
        assembler_.test(byte_ptr(kCostValue), asmjit::imm(progress_.plan.cache_mode.instruction_ways));
        assembler_.jz(add_cost_call(&call_fetch_miss, address, check.plan, done));
        // (a line in this set that a prefetch placed and no fetch has entered: whether it is this one)
        if (prefetches) {
            const int32_t set = int32_t(cache::set_of(check.pc) * cache::kWays);
            assembler_.cmp(cost_word(kCostPrefetchedOffset + set), asmjit::imm(0));
            assembler_.jne(add_cost_call(&call_fetch_line, address, check.plan, done));
        }
    }
    static_assert(kCostFlowHeldOffset == kCostFlowPendingOffset + 4);
    assembler_.mov(qword_ptr(kCostBase, kCostFlowPendingOffset), asmjit::imm(0));
    if (prefetches) {
        const bool from_fills = config.prefetch_places == CostConfig::kPrefetchFromFills;
        assembler_.mov(cost_word(kCostPrefetchLineOffset), imm32(from_fills ? check.line : CostState::kNoLine));
    }
    assembler_.bind(done);
}

// CostModel::prefetch_place
void X86BlockAssembler::check_prefetch(const PrefetchCheck& check) {
    const asmjit::Label done = assembler_.new_label();
    load_cost_base();
    assembler_.cmp(cost_word(kCostPrefetchLineOffset), imm32(check.line));
    if (check.reads_seq) {
        assembler_.jne(add_cost_call(&call_prefetch, {.constant = check.pc}, 0, done));
        assembler_.bind(done);
        return;
    }
    assembler_.je(done);
    assembler_.mov(cost_word(kCostPrefetchLineOffset), imm32(check.line));
    if (check.next_presence != nullptr) {
        assembler_.mov(kCostValue, address_of(check.next_presence));
        assembler_.test(byte_ptr(kCostValue), asmjit::imm(progress_.plan.cache_mode.instruction_ways));
        assembler_.jz(add_cost_call(&call_prefetch, {.constant = check.pc}, 0, done));
    }
    assembler_.bind(done);
}

// CostModel::literal, of one that the cache can hold
void X86BlockAssembler::check_cached_literal(uint32_t address, const uint8_t* presence) {
    const CostConfig& config = progress_.plan.cost_model->cfg;
    const bool own_since = progress_.charge.literal_since;
    const asmjit::Label done = assembler_.new_label();
    assembler_.mov(kCostValue, address_of(presence));
    assembler_.movzx(ecx, byte_ptr(kCostValue));
    load_cost_base();
    assembler_.test(cost_word(kCostDataWaysOffset), ecx);
    assembler_.jz(add_cost_call(own_since ? &call_with_since<&CostModel::jit_cacheable_load, true>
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

// CostModel::cached_data for an access to the plain memory, which has been made; eax is its offset divided by `scale`.
void X86BlockAssembler::check_cached_access(uint32_t scale, uint32_t words) {
    const CostModel& model = *progress_.plan.cost_model;
    const uint32_t base = progress_.plan.plain_memory->base;
    const GuestAddress address{.from_eax = true, .scale = scale, .constant = base};
    const asmjit::Label done = assembler_.new_label();
    switch (progress_.charge.cached_access) {
        case CachedAccess::None: return;
        case CachedAccess::Load:
            assembler_.mov(edx, eax);
            if (scale > 1) {
                assembler_.shl(edx, asmjit::imm(std::countr_zero(scale)));
            }
            assembler_.add(edx, imm32(base - model.cfg.ram_lo));
            assembler_.shr(edx, asmjit::imm(cache::kLineShift));
            assembler_.mov(kCostValue, address_of(model.ram_presence()));
            assembler_.movzx(ecx, byte_ptr(kCostValue, rdx));
            load_cost_base();
            assembler_.test(cost_word(kCostDataWaysOffset), ecx);
            assembler_.jz(add_cost_call(&call_with_since<&CostModel::jit_data>, address, 0, done));
            store_access_kind(address, 0);
            break;
        case CachedAccess::Store:
            load_cost_base();
            assembler_.cmp(cost_word(kCostDataWaysOffset), asmjit::imm(0));
            assembler_.je(add_cost_call(&call_with_since<&CostModel::jit_data>, address, 1, done));
            charge_store_after_fill(address);
            break;
        case CachedAccess::ListLoad:
            assembler_.jmp(add_cost_call(&call_with_since<&CostModel::jit_register_list>, address, words, done));
            break;
        case CachedAccess::ListStore:
            load_cost_base();
            assembler_.cmp(cost_word(kCostDataWaysOffset), asmjit::imm(0));
            assembler_.je(
                add_cost_call(&call_with_since<&CostModel::jit_register_list>, address, words | 0x8000'0000, done));
            charge_store_after_fill({.from_eax = true, .scale = scale, .constant = base + (words - 1) * 4});
            break;
    }
    assembler_.bind(done);
}

// A store soon after a fill waits for the rest of it.
void X86BlockAssembler::charge_store_after_fill(const GuestAddress& last_word) {
    const CostConfig& config = progress_.plan.cost_model->cfg;
    const uint32_t within = config.store_after_fill_within;
    const bool known = pending_history_.since != PendingHistory::kNone;
    const bool can_be_near = known ? uint32_t(pending_history_.since) < within : within != 0;
    if (config.fill_ws > config.fill_first_ws && can_be_near) {
        const asmjit::Label no_fill = assembler_.new_label();
        if (!known && within <= CostConfig::kSinceFlow) {
            since_in_cost_value(pending_history_.since_increments);
            assembler_.cmp(ecx, imm32(within));
            assembler_.jae(no_fill);
        }
        load_cost_base();
        assembler_.cmp(cost_word(kCostFillStreakOffset), asmjit::imm(CostState::kStreakFill));
        assembler_.jne(no_fill);
        advance_cycles(config.fill_ws - config.fill_first_ws);
        assembler_.bind(no_fill);
    }
    store_access_kind(last_word, CostState::kStreakStore);
}

// CostState::fill_streak after an access that hit: kStreakFilled in the line of the last fill, else `other_kind`, which
// is 0 or kStreakStore. (eax stays.)
void X86BlockAssembler::store_access_kind(const GuestAddress& address, uint32_t other_kind) {
    static_assert(CostState::kStreakFilled == 3 && CostState::kStreakStore == 2);
    if (!address.from_eax) {
        assembler_.mov(ecx, imm32(address.constant >> cache::kLineShift));
    } else {
        assembler_.mov(ecx, eax);
        if (address.scale > 1) {
            assembler_.shl(ecx, asmjit::imm(std::countr_zero(address.scale)));
        }
        if (address.constant != 0) {
            assembler_.add(ecx, imm32(address.constant));
        }
        assembler_.shr(ecx, asmjit::imm(cache::kLineShift));
    }
    load_cost_base();
    assembler_.cmp(ecx, cost_word(kCostDataLineOffset));
    assembler_.sete(cl);
    assembler_.movzx(ecx, cl);
    if (other_kind == 0) {
        assembler_.lea(ecx, ptr(rcx, rcx, 1));
    } else {
        assembler_.add(ecx, imm32(other_kind));
    }
    assembler_.mov(cost_word(kCostFillStreakOffset), ecx);
}

// ---------------------------------------------------------------------- the block

void X86BlockAssembler::begin_block(const BlockPlan& plan) {
    out_of_code_memory_ = false;
    if (plan.plain_memory != nullptr && checks_for_ != *plan.plain_memory) {
        install_access_checks(*plan.plain_memory);
    }
    restart_code();
    require_ok(code_.new_section(asmjit::Out(cold_), ".cold", SIZE_MAX, asmjit::SectionFlags::kExecutable, 1, 1),
               "asmjit cold section");
    progress_.begin(plan);
    pending_history_ = PendingHistory{};
    condition_flags_.reset();
    spill_ = SpillState{};
    spill_states_.clear();
    fallbacks_.clear();
    cost_calls_.clear();
    link_sites_.clear();
}

// (the fetch and a literal before the instruction has anything in a scratch register: a miss calls the model)
void X86BlockAssembler::begin_instruction(uint32_t index, InstructionForm form, const InstructionCharge& charge) {
    progress_.advance(index, charge);
    pinned_.reset();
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

// Taken branches stay with the main path, and the rest of the exits go to the cold section.
std::expected<NativeBlock, AllocationError> X86BlockAssembler::finish(CodeMemory& memory) {
    for (const PendingExit& exit : progress_.exits) {
        if (exit.kind == PendingExit::Kind::Jump) {
            emit_pending_exit(exit);
        }
    }
    assembler_.section(cold_);
    for (const PendingExit& exit : progress_.exits) {
        if (exit.kind != PendingExit::Kind::Jump) {
            emit_pending_exit(exit);
        }
    }
    for (const CostCall& call : cost_calls_) {
        assembler_.bind(call.entry);
        emit_cost_call(call);
        assembler_.jmp(call.resume);
    }

    if (out_of_code_memory_ || progress_.out_of_chain_links) {
        return std::unexpected(AllocationError::kOutOfCodeMemory);
    }
    errors_.throw_if_failed("x86-64 code");
    const auto installed = install_split_code(code_, cold_, memory);
    if (!installed) {
        return std::unexpected(installed.error());
    }
    const uint64_t base = reinterpret_cast<uint64_t>(*installed);
    for (const LinkSite& site : link_sites_) {
        site.link->patch_site =
            reinterpret_cast<uint32_t*>(base + code_.label_offset_from_base(site.end.id()) - sizeof(uint32_t));
        site.link->unfilled_site = reinterpret_cast<uint32_t*>(shared_unchained_);
    }
    return reinterpret_cast<NativeBlock>(*installed);
}

}  // namespace

std::unique_ptr<BlockAssembler> make_block_assembler() {
    return std::make_unique<X86BlockAssembler>();
}

}  // namespace sim::mcore::jit

#endif
