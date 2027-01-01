#include "jit/asmjit_support.h"

#include <algorithm>
#include <utility>

namespace sim::mcore::jit {

void RecordingErrorHandler::handle_error(asmjit::Error error, const char* message, asmjit::BaseEmitter* /*origin*/) {
    if (failed_) {
        return;
    }

    failed_ = true;
    message_ = std::string(asmjit::stringify_error(error)) + ": " + message;
}

void RecordingErrorHandler::clear() {
    failed_ = false;
    message_.clear();
}

void RecordingErrorHandler::throw_if_failed(const char* what) const {
    if (failed_) {
        throw JitError(std::string(what) + ": " + message_);
    }
}

void require_ok(asmjit::Error error, const char* what) {
    if (error != asmjit::Error::kOk) {
        throw JitError(std::string(what) + ": " + asmjit::stringify_error(error));
    }
}

std::expected<void*, AllocationError> install_code(asmjit::CodeHolder& code, CodeMemory& memory) {
    require_ok(code.flatten(), "asmjit flatten");
    require_ok(code.resolve_cross_section_fixups(), "asmjit resolve fixups");

    // The size is an upper bound: relocation can only shrink it, and the tail then stays unused.
    const size_t size_bytes = code.code_size();

    CodeMemory::WritableScope scope = memory.make_writable();
    auto allocation = scope.allocate(size_bytes);
    if (!allocation) {
        return std::unexpected(allocation.error());
    }

    std::byte* destination = allocation->data();
    std::byte* const address = memory.executable_address(destination);

    require_ok(code.relocate_to_base(reinterpret_cast<uint64_t>(address)), "asmjit relocate");
    require_ok(code.copy_flattened_data(destination, size_bytes), "asmjit copy");

    return address;
}

std::expected<void*, AllocationError> install_split_code(asmjit::CodeHolder& code, asmjit::Section* cold,
                                                         CodeMemory& memory) {
    require_ok(code.flatten(), "asmjit flatten");

    asmjit::Section* const text = code.text_section();
    const size_t text_bytes = text->buffer_size();
    const size_t cold_bytes = cold->buffer_size();

    CodeMemory::WritableScope scope = memory.make_writable();
    auto text_allocation = scope.allocate(text_bytes);
    if (!text_allocation) {
        return std::unexpected(text_allocation.error());
    }

    auto cold_allocation = scope.allocate_cold(cold_bytes);
    if (!cold_allocation) {
        return std::unexpected(cold_allocation.error());
    }

    // (the cold end is above the code: the section's offset from .text is its distance, and the address table, which
    // no jump uses, goes after it)
    std::byte* const text_address = memory.executable_address(text_allocation->data());
    std::byte* const cold_address = memory.executable_address(cold_allocation->data());
    const uint64_t cold_offset = uint64_t(cold_address - text_address);
    cold->set_offset(cold_offset);
    if (code.has_address_table_section()) {
        code.address_table_section()->set_offset(cold_offset + cold_bytes);
    }

    require_ok(code.resolve_cross_section_fixups(), "asmjit resolve fixups");

    require_ok(code.relocate_to_base(reinterpret_cast<uint64_t>(text_address)), "asmjit relocate");
    if (code.has_address_table_section() && code.address_table_section()->virtual_size() != 0) {
        throw JitError("a jump of the code does not reach its target");
    }

    require_ok(code.copy_section_data(text_allocation->data(), text_bytes, text->section_id()), "asmjit copy");
    if (cold_bytes != 0) {
        require_ok(code.copy_section_data(cold_allocation->data(), cold_bytes, cold->section_id()), "asmjit copy");
    }

    return text_address;
}

CostTotals& CostTotals::operator+=(const CostTotals& other) {
    cycles += other.cycles;
    flash_fetch_off_page += other.flash_fetch_off_page;
    flash_data_off_page += other.flash_data_off_page;
    return *this;
}

void PendingHistory::merge(const HistoryCommit& commit) {
    if (commit.seq == HistoryCommit::kIncrement) {
        if (seq != kNone) {
            seq = int16_t(std::min<uint32_t>(uint32_t(seq) + 1, CostModel::kSeqCap));
        } else if (++seq_increments >= CostModel::kSeqCap) {
            // (min(m + kSeqCap, kSeqCap) is kSeqCap whatever memory's m)
            seq = int16_t(CostModel::kSeqCap);
            seq_increments = 0;
        }
    } else if (commit.seq != HistoryCommit::kNone) {
        seq = commit.seq;
        seq_increments = 0;
    }

    if (commit.pair != HistoryCommit::kNone) {
        pair = commit.pair;
    }

    if (commit.bus_phase != HistoryCommit::kNone) {
        bus_phase = commit.bus_phase;
    }

    if (commit.prev_mem != HistoryCommit::kNone) {
        prev_mem = commit.prev_mem;
    }

    if (commit.since == HistoryCommit::kIncrement) {
        if (since != kNone) {
            since = int8_t(CostModel::since_after(uint32_t(since), 1));
        } else if (since_increments < kSinceCap) {
            since_increments++;
        }
    } else if (commit.since != HistoryCommit::kNone) {
        since = commit.since;
        since_increments = 0;
    }
}

PendingHistory PendingHistory::kept_by_reset(bool accessed_data) const {
    PendingHistory kept;
    kept.since = since;
    kept.since_increments = since_increments;
    HistoryCommit own;
    own.since = int8_t(accessed_data ? 0 : CostConfig::kSinceFlow);
    kept.merge(own);
    return kept;
}

namespace {

using namespace pending_encoding;

uint32_t encode_value(int16_t value) {
    return value == PendingHistory::kNone ? 0 : uint32_t(value) + 1;
}

}  // namespace

uint32_t encode_pending_history(const PendingHistory& history) {
    uint32_t encoded = 0;

    if (history.seq != PendingHistory::kNone) {
        encoded |= encode_value(history.seq);
    } else if (history.seq_increments != 0) {
        encoded |= kSeqIncrements + history.seq_increments;
    }

    if (history.pair != PendingHistory::kNone) {
        encoded |= encode_value(history.pair) << kPairShift;
    }

    encoded |= encode_value(history.bus_phase) << kBusPhaseShift;
    encoded |= encode_value(history.prev_mem) << kPrevMemShift;
    if (history.since != PendingHistory::kNone) {
        encoded |= encode_value(history.since) << kSinceShift;
    } else {
        encoded |= uint32_t(history.since_increments) << kSinceIncrementsShift;
    }

    return encoded;
}

MCORE_MODEL_CALL int32_t call_fetch_line(CostModel* model, uint32_t pc, uint32_t plan, uint32_t pending) {
    return CostModel::jit_fetch_line_with(model, pc, pending_seq(model->state, pending),
                                          pending_prev_mem(model->state, pending), plan);
}
MCORE_MODEL_CALL int32_t call_fetch_miss(CostModel* model, uint32_t pc, uint32_t plan, uint32_t pending) {
    return CostModel::jit_fetch_miss(model, pc, pending_seq(model->state, pending),
                                     pending_prev_mem(model->state, pending), plan);
}
MCORE_MODEL_CALL int32_t call_prefetch(CostModel* model, uint32_t pc, uint32_t /*argument*/, uint32_t pending) {
    return CostModel::jit_prefetch(model, pc, pending_seq(model->state, pending));
}
MCORE_MODEL_CALL int32_t call_jump(CostModel* model, uint32_t target, uint32_t pc, uint32_t pending) {
    return int32_t(model->jump_ws_after(pc, target, pending_seq(model->state, pending))) - int32_t(model->flow_ws());
}

CostUpdate cost_update(const CostTotals& in_memory, const CostTotals& target, const PageBufferLines& lines_in_memory,
                       const PageBufferLines& lines) {
    CostUpdate update;
    update.cycles = int64_t(target.cycles - in_memory.cycles);

    const auto add = [&](int32_t offset, uint64_t from, uint64_t to) {
        if (to != from) {
            update.additions.push_back({offset, to - from});
        }
    };

    add(kCostFetchOffPageOffset, in_memory.flash_fetch_off_page, target.flash_fetch_off_page);
    add(kCostDataOffPageOffset, in_memory.flash_data_off_page, target.flash_data_off_page);

    for (uint32_t buffer = 0; buffer < kPageBufferCount; buffer++) {
        const bool stale = lines[buffer] && lines[buffer] != lines_in_memory[buffer];
        if (stale) {
            update.line_stores.push_back({buffer_line_offset(buffer), *lines[buffer]});
        }
    }

    return update;
}

// ---------------------------------------------------------------------- BlockProgress

void BlockProgress::begin(const BlockPlan& block_plan) {
    exits.clear();
    *this = BlockProgress{.plan = block_plan, .exits = std::move(exits)};
}

void BlockProgress::advance(uint32_t instruction_index, const InstructionCharge& cost) {
    index = instruction_index;
    charge = cost;
    accounted_before = accounted;
    accounted += cost.static_part;
    lines_before = lines;
    lines = cost.lines_after;
}

ChainLink* BlockProgress::allocate_chain_link() {
    ChainLink* const link = plan.chain_links->allocate();
    out_of_chain_links |= link == nullptr;
    return link;
}

CostUpdate BlockProgress::catch_up(const CostTotals& target, const PageBufferLines& target_lines) {
    CostUpdate update = cost_update(in_memory, target, lines_in_memory, target_lines);
    in_memory = target;
    for (size_t buffer = 0; buffer < kPageBufferCount; buffer++) {
        if (target_lines[buffer]) {
            lines_in_memory[buffer] = target_lines[buffer];
        }
    }
    return update;
}

CostTotals BlockProgress::totals_for_helper() const {
    CostTotals totals = accounted_before;
    totals.cycles++;
    return totals;
}

void BlockProgress::forget_after_helper() {
    accounted = in_memory;
    lines = PageBufferLines{};
    lines_in_memory = PageBufferLines{};
}

void BlockProgress::note_checked(const PageBufferCheck& check) {
    lines_in_memory[check.buffer] = check.line;
    // A fetch's miss has been counted: a helper that starts the instruction afresh has to find the line.
    if (check.fetch) {
        lines_before[check.buffer] = check.line;
    }
}

// ---------------------------------------------------------------------- HostBlockAssembler

PendingExit HostBlockAssembler::make_exit(PendingExit::Kind kind) {
    PendingExit exit;
    exit.kind = kind;
    exit.label = new_label();
    exit.instruction_index = progress_.index;
    exit.totals = progress_.totals_for_helper();
    exit.totals_in_memory = progress_.in_memory;
    exit.lines = progress_.lines_before;
    exit.lines_in_memory = progress_.lines_in_memory;
    exit.history = pending_history_;
    return exit;
}

const PendingExit& HostBlockAssembler::add_helper_instead(const HelperCall& helper) {
    PendingExit exit = make_exit(PendingExit::Kind::HelperInstead);
    exit.helper = helper;
    exit.host_state = note_exit_host_state();
    return progress_.exits.emplace_back(std::move(exit));
}

PendingExit HostBlockAssembler::make_memory_fallback(const MemoryAccess& access) {
    PendingExit fallback = make_exit(PendingExit::Kind::MemoryFallback);
    fallback.resume = new_label();
    fallback.helper = access.helper;
    if (!access.store && access.word_count == 0) {
        fallback.load_size = access.size;
        fallback.load_register = access.data_register;
    }
    fallback.cached_access = progress_.charge.cached_access;
    fallback.dynamic_pair = progress_.charge.dynamic_pair;
    fallback.target_pc = progress_.pc() + kInstructionSize;
    fallback.link = progress_.allocate_chain_link();
    return fallback;
}

const PendingExit& HostBlockAssembler::add_jump_exit(uint32_t target_pc) {
    PendingExit exit = make_exit(PendingExit::Kind::Jump);
    exit.target_pc = target_pc;
    exit.totals = progress_.accounted;
    exit.totals.cycles += uint64_t(int64_t{progress_.charge.taken_extra_cycles});  // (a fold takes one less)
    exit.lines = progress_.lines;
    exit.history_reset = progress_.charge.history_reset_when_taken;
    exit.taken_by_seq = progress_.charge.taken_by_seq;
    exit.link = progress_.allocate_chain_link();
    exit.host_state = note_exit_host_state();
    return progress_.exits.emplace_back(std::move(exit));
}

void HostBlockAssembler::leave_for(uint32_t target_pc) {
    write_back_before_leaving();
    store_history_before_leaving();
    apply_cost_update(progress_.catch_up(progress_.accounted, progress_.lines));
    leave_through_link(target_pc, progress_.allocate_chain_link());
}

void HostBlockAssembler::emit_pending_exit(const PendingExit& exit) {
    switch (exit.kind) {
        case PendingExit::Kind::Jump:
            bind(exit.label);
            write_back_for_exit(exit);
            emit_exit_history(exit);
            apply_cost_update(cost_update(exit.totals_in_memory, exit.totals, exit.lines_in_memory, exit.lines));
            leave_through_link(exit.target_pc, exit.link);
            return;
        case PendingExit::Kind::MemoryFallback: emit_memory_fallback(exit); return;
        case PendingExit::Kind::PageBufferMiss: emit_page_buffer_miss(exit); return;
        case PendingExit::Kind::HelperInstead: emit_helper_instead(exit); return;
    }
}

}  // namespace sim::mcore::jit
