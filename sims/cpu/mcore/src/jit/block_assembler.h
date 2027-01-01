// Between the translator and a host's code generator. The translator (translator.cpp) decides what each instruction
// becomes and asks for it here in the guest's terms; an implementation for each host (assembler_x86_64.cpp,
// assembler_aarch64.cpp) chooses registers and instructions.
//
// A block is emitted in order: begin_block(), then begin_instruction() and what the instruction becomes for each, then
// end_block() unless the last one jumped, and finish(). The guest's values live in the host's registers, and the
// assembler puts them back into CpuState around every helper and on the way to the engine.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <vector>

#include "common/jit/code_memory.h"
#include "common/jit/jit_error.h"
#include "jit/chain_links.h"
#include "jit/native_abi.h"
#include "mcore/cost.h"

namespace sim::mcore::jit {

using sim::jit::AllocationError;
using sim::jit::CodeMemory;
using sim::jit::JitError;

// A slot is one of r0 to r15, or the condition bit.
inline constexpr uint32_t kConditionSlot = kRegisters;
inline constexpr uint32_t kSlotCount = kRegisters + 1;

// rx = rx op ry, or op an immediate.
enum class AluOperation : uint8_t {
    Add,
    Subtract,
    ReverseSubtract,  // the other one minus rx
    And,
    Or,
    // by registers only
    AndNot,  // rx & ~ry
    Xor,
    Multiply,
    MultiplySignedHalfwords,
    AddHalfwordIndex,  // rx + 2 ry
    AddWordIndex,      // rx + 4 ry
};

enum class UnaryOperation : uint8_t {
    Complement,
    AbsoluteValue,
    ZeroExtendByte,
    ZeroExtendHalfword,
    SignExtendByte,
    SignExtendHalfword,
    LeadingZeros,
};

enum class ShiftOperation : uint8_t {
    Left,
    RightLogical,
    RightArithmetic,
    RotateLeft,  // by an immediate only
};

// By one, and the lost bit to C.
enum class CarryShiftOperation : uint8_t {
    LeftIntoCarry,
    RightLogicalIntoCarry,
    RightArithmeticIntoCarry,
    RotateRightThroughCarry,  // and C to bit 31
};

enum class CarryArithmetic : uint8_t {
    AddWithCarry,
    SubtractWithBorrow,  // C is no borrow, before and after
};

// What sets C.
enum class Comparison : uint8_t {
    HigherOrSame,  // unsigned
    LessSigned,
    NotEqual,
    SharesSetBit,  // rx & ry is not 0; registers only
    BitSet,        // the immediate is the bit's number; immediates only
};

enum class DecrementTest : uint8_t { NotZero, Positive, Negative };

enum class ConditionalUpdate : uint8_t {
    MoveIfSet,
    MoveIfClear,
    ClearIfSet,
    ClearIfClear,
    IncrementIfSet,
    IncrementIfClear,
    DecrementIfSet,
    DecrementIfClear,
};

// What runs the instruction instead where its native form does not apply.
struct HelperCall {
    InstructionHelper function = nullptr;
    uint64_t insn_bits = 0;
};

// A load or store of 1, 2 or 4 bytes between data_register and base_register + displacement, or an ldm or stm.
struct MemoryAccess {
    bool store = false;
    uint32_t size = 0;
    uint32_t data_register = 0;
    uint32_t base_register = 0;
    uint32_t displacement = 0;
    uint32_t word_count = 0;  // of a list, from data_register up to r15, without displacement
    HelperCall helper{};
};

// To a target known only as it runs.
struct DynamicJump {
    std::optional<uint32_t> target_register{};
    const uint8_t* target_literal = nullptr;  // or the word here
    uint32_t expected_target = 0;             // which was this at translation: while it is, the exit chains to there
    std::optional<uint32_t> return_address{};   // for r15, after the target has been read
};

// rx to or from a control register. For a user's program it is the helper's.
struct ControlRegisterMove {
    uint32_t rx = 0;
    uint32_t number = 0;
    HelperCall helper{};
};

// ---------------------------------------------------------------------- what it costs
// The translator works out from the cost model (mcore/cost.h) what each instruction takes: what is known from the
// block, and what the code has to look at as it runs. The names are the model's.

// What the code adds to CpuState::cycles and to CostState's counts, in one go at the exits and before a helper.
struct CostTotals {
    uint64_t cycles = 0;
    uint64_t flash_fetch_off_page = 0;
    uint64_t flash_data_off_page = 0;

    CostTotals& operator+=(const CostTotals& other);
    bool operator==(const CostTotals&) const = default;
};

// The line that each page buffer of the flash holds, where the translation knows it.
using PageBufferLines = std::array<std::optional<uint32_t>, kPageBufferCount>;

// A page buffer that may hold another line than the fetch or the literal needs: then it gets it, in `wait_cycles` more.
struct PageBufferCheck {
    uint32_t buffer = 0;
    uint32_t line = 0;
    uint32_t wait_cycles = 0;
    bool fetch = false;
};

// mult's cycle for a multiplier that does not fit in 16 bits. `overlap_pc`: one that the fetch of the next line can
// overlap (CostModel::overlaps).
struct MultiplierCycles {
    uint32_t multiplier_register = 0;
    std::optional<uint32_t> overlap_pc{};
};

// The code cached: the fetch enters a line.
struct FetchLineCheck {
    uint32_t pc = 0;
    uint32_t line = 0;
    uint32_t plan = 0;         // CostModel::fill_plan
    bool known_other = false;  // it has come from another one for certain
    const uint8_t* presence = nullptr;  // the line's byte of the model's presence table; null: it is not cacheable
};

// The code cached: the fetch reads the last word of a line, and the cache prefetches the next
// (CostModel::prefetch_place).
struct PrefetchCheck {
    uint32_t pc = 0;
    uint32_t line = 0;
    bool reads_seq = false;  // only if the run came here in sequence, which the model finds out
    const uint8_t* next_presence = nullptr;
};

// A data access with the cache on, charged as a hit; where it is none the model says what is missing.
enum class CachedAccess : uint8_t { None, Load, Store, ListLoad, ListStore };

// What an instruction leaves of CostModel::history for the next one.
struct HistoryCommit {
    static constexpr int8_t kNone = -1;
    static constexpr int8_t kIncrement = -2;  // of seq and since: one more, up to its cap
    int16_t seq = kNone;
    int8_t pair = kNone;
    int8_t bus_phase = kNone;
    int8_t prev_mem = kNone;
    int8_t since = kNone;
};

// The commits that the code has not stored yet. They are merged here and stored where something reads them: a helper, a
// call of the model, an exit. What is overwritten before that is never stored.
struct PendingHistory {
    static constexpr int8_t kNone = -1;
    // The highest that CostState::since_access counts to. (Memory can hold kSinceFlow, which an increment leaves.)
    static constexpr uint32_t kSinceCap = CostConfig::kSinceCap - 1;
    static constexpr uint32_t kNoFetchLine = ~0u;

    int16_t seq = kNone;         // or kNone: what memory has, and
    uint8_t seq_increments = 0;  // so many more
    int8_t pair = kNone;
    int8_t bus_phase = kNone;
    int8_t prev_mem = kNone;
    int8_t since = kNone;  // as seq
    uint8_t since_increments = 0;
    uint32_t fetch_line = kNoFetchLine;  // (of a host that holds it back)

    bool has_seq() const {
        return seq != kNone || seq_increments != 0;
    }
    bool has_since() const {
        return since != kNone || since_increments != 0;
    }
    bool empty() const {
        return !has_seq() && pair == kNone && bus_phase == kNone && prev_mem == kNone && !has_since() &&
               fetch_line == kNoFetchLine;
    }

    void merge(const HistoryCommit& commit);
    // What is still to be stored after a taken change of flow has reset the rest: since_access, by the instruction
    // itself.
    PendingHistory kept_by_reset(bool accessed_data) const;
};

// A pending history packed into the argument of a call of the model: each field is 0 for none, or its value and one.
namespace pending_encoding {
inline constexpr uint32_t kSeqIncrements = 512;  // ten bits of seq: a value, or from here on increments
inline constexpr uint32_t kSeqMask = 0x3FF;
inline constexpr uint32_t kPairShift = 10;
inline constexpr uint32_t kBusPhaseShift = 12;
inline constexpr uint32_t kPrevMemShift = 14;
inline constexpr uint32_t kSinceShift = 17;
inline constexpr uint32_t kSinceIncrementsShift = 20;
static_assert(CostModel::kSeqCap + 1 < kSeqIncrements && kSeqIncrements + CostModel::kSeqCap <= kSeqMask);
static_assert(CostModel::kPairLrw + 1 <= 3 && CostConfig::kSinceFlow + 1 <= 7 && PendingHistory::kSinceCap <= 3);
}  // namespace pending_encoding

uint32_t encode_pending_history(const PendingHistory& history);

// CostState's fields with a packed history over them.
inline uint32_t pending_seq(const CostState& state, uint32_t encoded) {
    using namespace pending_encoding;
    const uint32_t seq = encoded & kSeqMask;
    if (seq >= kSeqIncrements) {
        return std::min(state.seq + (seq - kSeqIncrements), CostModel::kSeqCap);
    }
    return seq != 0 ? seq - 1 : state.seq;
}
inline uint32_t pending_prev_mem(const CostState& state, uint32_t encoded) {
    const uint32_t prev_mem = (encoded >> pending_encoding::kPrevMemShift) & 7;
    return prev_mem != 0 ? prev_mem - 1 : state.prev_mem;
}
inline uint32_t pending_since(const CostState& state, uint32_t encoded) {
    using namespace pending_encoding;
    const uint32_t since = (encoded >> kSinceShift) & 7;
    return since != 0 ? since - 1 : CostModel::since_after(state.since_access, (encoded >> kSinceIncrementsShift) & 3);
}

// How native code calls the model. On AArch64 clang can have the callee keep x9 to x15 too, so that the code around a
// call saves less; GCC has no such convention.
#if defined(__clang__) && defined(__aarch64__)
#define MCORE_MODEL_CALL __attribute__((preserve_most))
inline constexpr bool kModelCallKeepsX9ToX15 = true;
#else
#define MCORE_MODEL_CALL
inline constexpr bool kModelCallKeepsX9ToX15 = false;
#endif

// The calls. Each gives the cycles beyond those charged, and sees CostState as the pending history leaves it without
// storing that.
using ModelCall = int32_t(MCORE_MODEL_CALL*)(CostModel*, uint32_t address, uint32_t argument, uint32_t pending);

MCORE_MODEL_CALL int32_t call_fetch_line(CostModel* model, uint32_t pc, uint32_t plan, uint32_t pending);
MCORE_MODEL_CALL int32_t call_fetch_miss(CostModel* model, uint32_t pc, uint32_t plan, uint32_t pending);
MCORE_MODEL_CALL int32_t call_prefetch(CostModel* model, uint32_t pc, uint32_t, uint32_t pending);
MCORE_MODEL_CALL int32_t call_jump(CostModel* model, uint32_t target, uint32_t pc, uint32_t pending);

template <int32_t (*kCall)(CostModel*, uint32_t, uint32_t)>
MCORE_MODEL_CALL int32_t call_without_history(CostModel* model, uint32_t address, uint32_t argument, uint32_t) {
    return kCall(model, address, argument);
}
// A data access. kLiteralMiss: an lrw's miss, after which since_access is 0 (InstructionCharge::literal_since).
template <int32_t (*kCall)(CostModel*, uint32_t, uint32_t), bool kLiteralMiss = false>
MCORE_MODEL_CALL int32_t call_with_since(CostModel* model, uint32_t address, uint32_t argument, uint32_t pending) {
    const uint32_t since = model->state.since_access;
    model->state.since_access = pending_since(model->state, pending);
    const int32_t cycles = kCall(model, address, argument);
    model->state.since_access = kLiteralMiss ? 0 : since;
    return cycles;
}
// The same for code that has stored since_access itself.
template <int32_t (*kCall)(CostModel*, uint32_t, uint32_t)>
MCORE_MODEL_CALL int32_t call_literal_miss(CostModel* model, uint32_t address, uint32_t argument, uint32_t) {
    const int32_t cycles = kCall(model, address, argument);
    model->state.since_access = 0;
    return cycles;
}

// What a taken branch costs beyond its charge, and CostState::loop_line after it, by CostState::seq: a fold needs so
// many instructions in sequence before it.
struct SeqTable {
    struct Range {
        uint32_t from = 0;  // up to the next one's
        int32_t cycles = 0;
        uint32_t loop_line = 0;
    };
    static constexpr size_t kMaxRanges = 6;
    std::array<Range, kMaxRanges> ranges{};
    uint32_t count = 1;
    bool dynamic = false;     // the code has to read seq
    bool store_loop = false;  // the code uncached: loop_line is stored
};

// The code uncached: an lrw from the flash, whose read the model charges. `argument`:
// CostModel::jit_uncached_literal's.
struct UncachedLiteral {
    uint32_t address = 0;
    uint32_t argument = 0;
};

// The helper runs the instruction where the word at `offset` in CostState has the value.
struct CostWordGuard {
    int32_t offset = 0;
    uint32_t value = 0;
    HelperCall helper{};
};

struct InstructionCharge {
    HistoryCommit commit;                // of the instruction before, as this one starts
    std::optional<CostWordGuard> guard;  // first of all
    std::optional<FetchLineCheck> fetch_line;
    std::optional<PrefetchCheck> prefetch;
    bool drops_prefetch = false;          // a data access goes ahead of a pending one
    CostTotals static_part;               // of a branch that is not taken
    int32_t taken_extra_cycles = 0;       // and what taking it adds
    std::vector<PageBufferCheck> checks;  // the fetch's, then the literal's
    PageBufferLines lines_after;
    std::optional<MultiplierCycles> multiplier;
    std::optional<uint32_t> literal_address;  // a literal that the cache can hold
    const uint8_t* literal_presence = nullptr;
    bool literal_since = false;  // its hit leaves since_access one more, its miss 0
    bool literal_use = false;    // the next instruction reads the register
    uint32_t lrw_read = 0;       // for CostState::lrw_read, or 0
    std::optional<UncachedLiteral> uncached_literal;
    CachedAccess cached_access = CachedAccess::None;
    bool dynamic_pair = false;  // CostState::pair decides whether it pairs with the access before it
    SeqTable taken_by_seq;
    bool history_reset_when_taken = false;
    bool taken_accesses_data = false;  // jmpi, jsri
};

enum class InstructionForm : uint8_t { Native, Helper };

struct BlockPlan {
    uint32_t start_pc = 0;
    uint32_t instruction_count = 0;
    const PlainMemory* plain_memory = nullptr;  // null: no access is native
    ChainLinkPool* chain_links = nullptr;
    CostModel* cost_model = nullptr;
    CacheMode cache_mode;  // the model's at the translation
};

class BlockAssembler {
   public:
    virtual ~BlockAssembler() = default;

    // The code that the blocks share, at the start of the empty `memory`.
    virtual void install_shared_code(CodeMemory& memory) = 0;
    virtual Trampoline trampoline() const = 0;
    // Where an exit enters a block, from its start.
    virtual uint32_t chain_entry_offset() const = 0;
    // ChainLink::entry of a link that is not filled.
    virtual NativeBlock unchained_entry() const = 0;
    // Point a link's own jump, if it has one, at its entry or away from it.
    virtual void patch_link(CodeMemory& memory, const ChainLink& link, NativeBlock entry) = 0;
    virtual void reset_link(CodeMemory& memory, const ChainLink& link) = 0;

    virtual void begin_block(const BlockPlan& plan) = 0;
    virtual void begin_instruction(uint32_t index, InstructionForm form, const InstructionCharge& charge) = 0;
    // What the block's last instruction leaves, before end_block().
    virtual void commit_history(const HistoryCommit& commit) = 0;
    // What only the run decides of a native instruction's cost, before its operation. Accesses, dynamic jumps and
    // control register moves do it themselves, once it is certain that the helper does not run them.
    virtual void charge_dynamic_cost() = 0;
    // Right after begin_instruction(): the helper runs it where CostState's word at `offset` has the value.
    virtual void helper_when_cost_word_equals(const CostWordGuard& guard) = 0;
    // So many cycles more if CostState::seq is not 0, after the native form.
    virtual void charge_when_seq_not_zero(uint32_t cycles) = 0;

    virtual void alu_register(AluOperation operation, uint32_t rx, uint32_t ry) = 0;
    virtual void alu_immediate(AluOperation operation, uint32_t rx, uint32_t immediate) = 0;
    virtual void unary(UnaryOperation operation, uint32_t rx) = 0;
    virtual void shift_immediate(ShiftOperation operation, uint32_t rx, uint32_t count) = 0;  // 1 to 31
    virtual void shift_by_register(ShiftOperation operation, uint32_t rx, uint32_t ry) = 0;   // by ry's low six bits
    virtual void shift_through_carry(CarryShiftOperation operation, uint32_t rx) = 0;
    virtual void carry_arithmetic(CarryArithmetic operation, uint32_t rx, uint32_t ry) = 0;
    virtual void compare_registers(Comparison comparison, uint32_t rx, uint32_t ry) = 0;
    virtual void compare_immediate(Comparison comparison, uint32_t rx, uint32_t immediate) = 0;
    virtual void test_no_zero_byte(uint32_t rx) = 0;
    virtual void decrement_and_test(DecrementTest test, uint32_t rx) = 0;
    virtual void conditional_update(ConditionalUpdate update, uint32_t rx, uint32_t ry) = 0;
    virtual void move_condition(uint32_t rx, bool inverted) = 0;
    virtual void move_register(uint32_t rx, uint32_t ry) = 0;
    virtual void move_constant(uint32_t rx, uint32_t value) = 0;
    virtual void generate_bit_from_register(uint32_t rx, uint32_t ry) = 0;  // 1 << ry's low six bits
    virtual void extract_byte(uint32_t ry, uint32_t byte_index) = 0;  // to r1, and C: not 0. Byte 0 is the highest
    virtual void load_literal(uint32_t rx, const uint8_t* literal) = 0;  // as it is when the instruction runs
    // Done natively where it is an access to the plain memory, else by the helper.
    virtual void plain_memory_access(const MemoryAccess& access) = 0;
    virtual void read_control_register(const ControlRegisterMove& move) = 0;
    virtual void write_control_register(const ControlRegisterMove& move) = 0;

    // Exits with a static target chain: they go on in the next block's code if its link is filled and the block fits
    // before the limit, and otherwise back to the engine with the link (BlockContext::unfilled_link).
    virtual void branch(bool if_set, uint32_t target) = 0;  // on C
    virtual void jump(uint32_t target) = 0;  // this and the next end the block
    virtual void dynamic_jump(const DynamicJump& jump) = 0;
    // Ends the block there unless the helper's outcome is Continue.
    virtual void run_instruction_helper(const HelperCall& helper) = 0;
    virtual void end_block() = 0;  // at the word after its last instruction

    // Copies the code into `memory`. Throws JitError if the host cannot encode something.
    virtual std::expected<NativeBlock, AllocationError> finish(CodeMemory& memory) = 0;
};

// This host's, or null: there is none.
std::unique_ptr<BlockAssembler> make_block_assembler();

}  // namespace sim::mcore::jit
