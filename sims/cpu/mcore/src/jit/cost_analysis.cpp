#include "jit/cost_analysis.h"

#include <algorithm>
#include <array>

namespace sim::mcore::jit {

namespace {

bool is_single_load(Op op) {
    return op == Op::Ld || op == Op::Ldh || op == Op::Ldb;
}
bool is_single_store(Op op) {
    return op == Op::St || op == Op::Sth || op == Op::Stb;
}
bool jumps_always(Op op) {
    return op == Op::Br || op == Op::Bsr || op == Op::Jsr || op == Op::Jsri || op == Op::Jmp || op == Op::Jmpi;
}

}  // namespace

bool accesses_data(Op op) {
    return is_single_load(op) || is_single_store(op) || op == Op::Lrw || op == Op::Ldm || op == Op::Stm ||
           op == Op::Ldq || op == Op::Stq || op == Op::Jmpi || op == Op::Jsri;
}

HistoryCommit CostAnalysis::take_commit() {
    const HistoryCommit commit = pending_;
    pending_ = HistoryCommit{};
    return commit;
}

void CostAnalysis::forget() {
    lines_ = PageBufferLines{};
    prefetch_line_.reset();
    seq_.reset();
    seq_increments_ = 0;
    pair_.reset();
    bus_phase_is_zero_ = false;
    prev_mem_.reset();
    since_.reset();
}

InstructionCharge CostAnalysis::charge(const Insn& insn, uint32_t pc, InstructionForm form) {
    InstructionCharge charge;
    charge.commit = take_commit();
    if (form == InstructionForm::Helper) {
        // (it charges all but the first cycle itself, and its fetch leaves its own line)
        charge.static_part.cycles = 1;
        forget();
        fetch_line_ = pc >> cache::kLineShift;
        return charge;
    }

    uint32_t cycles = CostModel::base(insn.op) + (insn.op == Op::Mtcr ? model_.mtcr_extra(insn.imm, 0) : 0);
    if (mode_.code_cached) {
        charge_fetch_line(pc, charge);
        charge_prefetch(pc, charge);
        charge.drops_prefetch = model_.cfg.prefetch_places != 0 && model_.cfg.prefetch_data_drops != 0 &&
                                accesses_data(insn.op) && (pc & (cache::kLineBytes - 1)) >= model_.cfg.prefetch_from;
    } else {
        charge_uncached(pc, true, charge, cycles);
    }

    if (insn.op == Op::Lrw || insn.op == Op::Jsri || insn.op == Op::Jmpi) {
        charge_literal(insn, pc, charge, cycles);
    } else if (accesses_data(insn.op)) {
        charge_data(insn, pc, charge, cycles);
    } else if (insn.op == Op::Mult) {
        charge.multiplier = MultiplierCycles{.multiplier_register = insn.y};
        if (model_.overlaps(pc)) {
            charge.multiplier->overlap_pc = pc;
        }
    } else if (insn.op == Op::Bt || insn.op == Op::Bf) {
        const uint32_t not_taken = model_.not_taken_ws(mode_, pc);
        cycles += not_taken;
        charge.taken_extra_cycles = taken_delta(insn, pc, charge) - int32_t(not_taken);
    } else if (insn.op == Op::Br || insn.op == Op::Bsr) {
        cycles = uint32_t(int32_t(cycles) + taken_delta(insn, pc, charge));
    } else if (insn.op == Op::Jmp || insn.op == Op::Jsr) {
        cycles += model_.flow_ws(mode_);
    }

    if (mode_.code_cached || model_.cfg.uncached_fold) {
        charge_history(insn, pc, charge, cycles);
    }
    charge.static_part.cycles = cycles;
    charge.lines_after = lines_;
    if (charge.uncached_literal) {
        lines_ = PageBufferLines{};  // (the model's call changes them)
    }
    return charge;
}

// ---------------------------------------------------------------------- data

// Native only for the plain memory, which the model takes for RAM.
void CostAnalysis::charge_data(const Insn& insn, uint32_t pc, InstructionCharge& charge, uint32_t& cycles) const {
    const bool list = insn.op == Op::Ldm || insn.op == Op::Stm;
    const uint32_t wait = plain_cached_ ? mode_.data_hit_ws : model_.fixed_wait(MemoryClass::Ram);
    if (list) {
        cycles += model_.register_list_ws(mode_, pc) + register_list_words(insn.imm) * (1 + wait);
    } else {
        cycles += wait;
    }
    if (plain_cached_) {
        charge.cached_access = insn.op == Op::Ldm        ? CachedAccess::ListLoad
                               : insn.op == Op::Stm      ? CachedAccess::ListStore
                               : is_single_store(insn.op) ? CachedAccess::Store
                                                          : CachedAccess::Load;
    }
}

void CostAnalysis::charge_literal(const Insn& insn, uint32_t pc, InstructionCharge& charge, uint32_t& cycles) {
    const MemoryClass memory = model_.memory_class(insn.imm);
    if (mode_.code_cached) {
        if (model_.cacheable(insn.imm)) {
            cycles += mode_.data_hit_ws;
            charge.literal_address = insn.imm;
            charge.literal_presence = presence_of(insn.imm);
        } else {
            cycles += memory == MemoryClass::Peripheral ? model_.cfg.periph_read_cached_ws : model_.fixed_wait(memory);
        }
    } else if (memory != MemoryClass::Flash) {
        charge_uncached(insn.imm, false, charge, cycles);
    } else if (insn.op == Op::Lrw) {
        charge.uncached_literal =
            UncachedLiteral{.address = insn.imm, .argument = pc | uint32_t{insn.x} << CostModel::kLiteralRegisterShift};
    } else {
        cycles += model_.cfg.flash_ws;  // (CostModel::literal)
    }

    if (insn.op != Op::Lrw) {
        cycles += model_.flow_ws(mode_);
        return;
    }
    if (mode_.code_cached) {
        charge.lrw_read = model_.cfg.periph_after_lrw_ws != 0 ? CostModel::lrw_read_mark(pc) : 0;
        charge.literal_use = model_.literal_use(pc, insn.imm, insn.x);
    }
}

// ---------------------------------------------------------------------- changes of flow

// CostModel::taken_delta, for the seq that is known; else for the lowest it can be, and what others add.
int32_t CostAnalysis::taken_delta(const Insn& insn, uint32_t pc, InstructionCharge& charge) const {
    SeqTable& table = charge.taken_by_seq;
    table.store_loop = !mode_.code_cached && model_.cfg.uncached_fold;
    const bool tracked = mode_.code_cached || model_.cfg.uncached_fold;
    const uint32_t lowest = !tracked ? 0 : seq_ ? *seq_ : std::min(seq_increments_, CostModel::kSeqCap);
    const int32_t at_lowest = model_.taken_delta(mode_, insn.op, pc, insn.imm, lowest);
    table.ranges[0] = {.loop_line = model_.loop_line_after(mode_, insn.op, pc, insn.imm, lowest)};
    table.count = 1;
    if (!tracked || seq_) {
        return at_lowest;
    }

    // (the model's costs change with seq at these alone)
    const uint32_t loop_length = insn.imm < pc ? (pc - insn.imm) / kInstructionSize : 0;
    std::array<uint32_t, 5> steps = {1, CostModel::kFoldAfter, CostModel::kBrFoldAfter, loop_length,
                                     std::max(loop_length, CostModel::kBrFoldAfter)};
    std::ranges::sort(steps);
    for (const uint32_t seq : steps) {
        if (seq <= lowest || seq > CostModel::kSeqCap) {
            continue;
        }
        const int32_t cycles = model_.taken_delta(mode_, insn.op, pc, insn.imm, seq) - at_lowest;
        const uint32_t loop_line = model_.loop_line_after(mode_, insn.op, pc, insn.imm, seq);
        const SeqTable::Range& last = table.ranges[table.count - 1];
        if (cycles != last.cycles || loop_line != last.loop_line) {
            table.ranges[table.count++] = {.from = seq, .cycles = cycles, .loop_line = loop_line};
        }
    }
    table.dynamic = table.count > 1;
    return at_lowest;
}

// ---------------------------------------------------------------------- the history

// CostModel::history, on the way that goes on at the next instruction; an exit resets it.
void CostAnalysis::charge_history(const Insn& insn, uint32_t pc, InstructionCharge& charge, uint32_t& cycles) {
    const Op op = insn.op;
    const bool data = accesses_data(op);
    charge.history_reset_when_taken = CostModel::is_conditional(op) || jumps_always(op);
    charge.taken_accesses_data = jumps_always(op) && data;

    HistoryCommit commit;
    const bool pairable =
        mode_.code_cached && (op == Op::Lrw ? model_.cacheable(insn.imm)
                                            : plain_cached_ && (is_single_load(op) || is_single_store(op)));
    if (pairable && !pair_) {
        charge.dynamic_pair = true;  // (the code stores what it leaves)
    } else if (pairable) {
        if (op == Op::Lrw ? *pair_ != CostModel::kPairLrw : *pair_ == CostModel::kPairAccess) {
            cycles -= CostModel::kPairSaving;
        }
    }

    if (seq_) {
        const uint32_t after = std::min(*seq_ + 1, CostModel::kSeqCap);
        if (after != *seq_) {
            commit.seq = int16_t(after);
        }
        seq_ = after;
    } else {
        commit.seq = HistoryCommit::kIncrement;
        if (++seq_increments_ >= CostModel::kSeqCap) {
            seq_ = CostModel::kSeqCap;
        }
    }
    if (!mode_.code_cached) {
        pending_ = commit;
        return;
    }

    if (pairable) {
        if (pair_) {
            const uint32_t kind = op == Op::Lrw ? CostModel::kPairLrw : CostModel::kPairAccess;
            pair_ = *pair_ != kind ? kind : 0;
            commit.pair = int8_t(*pair_);
        }
    } else if (pair_ != 0u) {
        commit.pair = 0;
        pair_ = 0;
    }

    if (!bus_phase_is_zero_) {
        commit.bus_phase = 0;
        bus_phase_is_zero_ = true;
    }

    const uint32_t slot = (pc >> 1) % (cache::kLineBytes / kInstructionSize);
    if (data || slot < CostModel::kFillWaitFromSlot) {
        const uint32_t after =
            CostModel::prev_mem_after(pc, data, 0, op == Op::Lrw && model_.cfg.lrw_late_slot_shift != 0);
        if (prev_mem_ != after) {
            commit.prev_mem = int8_t(after);
            prev_mem_ = after;
        }
    }

    commit_since(op, charge, commit);
    pending_ = commit;
}

void CostAnalysis::commit_since(Op op, InstructionCharge& charge, HistoryCommit& commit) {
    charge.literal_since = op == Op::Lrw && charge.literal_address && *charge.literal_address < model_.cfg.flash_end &&
                           model_.cfg.literal_keeps_history != 0;
    if (charge.literal_since) {
        since_.reset();  // (the code stores it, by whether the cache has the literal)
    } else if (accesses_data(op)) {
        if (since_ != 0u) {
            commit.since = 0;
            since_ = 0;
        }
    } else if (since_) {
        const uint32_t after = CostModel::since_after(*since_, 1);
        if (after != *since_) {
            commit.since = int8_t(after);
        }
        since_ = after;
    } else {
        commit.since = HistoryCommit::kIncrement;
    }
}

// ---------------------------------------------------------------------- the fetch

// The code cached: the first instruction of a line looks it up.
void CostAnalysis::charge_fetch_line(uint32_t pc, InstructionCharge& charge) {
    const uint32_t line = pc >> cache::kLineShift;
    if (fetch_line_ == line) {
        return;
    }
    charge.fetch_line = FetchLineCheck{.pc = pc,
                                       .line = line,
                                       .plan = model_.fill_plan(pc),
                                       .known_other = fetch_line_.has_value(),
                                       .presence = model_.cacheable(pc) ? presence_of(pc) : nullptr};
    fetch_line_ = line;
    prefetch_line_.reset();
}

// The code cached: the first instruction from byte CostConfig::prefetch_from of its line on has the fetch read the
// line's last word. Right at that byte it does only in sequence.
void CostAnalysis::charge_prefetch(uint32_t pc, InstructionCharge& charge) {
    const uint32_t offset = pc & (cache::kLineBytes - 1);
    const uint32_t line = pc >> cache::kLineShift;
    if (model_.cfg.prefetch_places == 0 || offset < model_.cfg.prefetch_from || prefetch_line_ == line) {
        return;
    }
    const uint32_t next = (line + 1) << cache::kLineShift;
    PrefetchCheck check{.pc = pc, .line = line, .next_presence = model_.cacheable(next) ? presence_of(next) : nullptr};
    if (offset < model_.cfg.prefetch_from + kInstructionSize) {
        if (seq_ == 0u) {
            return;
        }
        check.reads_seq = !seq_ && seq_increments_ == 0;
    }
    if (!check.reads_seq) {
        prefetch_line_ = line;
    }
    charge.prefetch = check;
}

// The fetch or a literal with the cache off.
void CostAnalysis::charge_uncached(uint32_t address, bool fetch, InstructionCharge& charge, uint32_t& cycles) {
    const MemoryClass memory = model_.memory_class(address);
    if (memory != MemoryClass::Flash) {
        cycles += fetch ? 0 : model_.fixed_wait(memory);
        return;
    }
    const uint32_t buffer = model_.page_buffer_of(address);
    const uint32_t line = model_.flash_line_of(address);
    const std::optional<uint32_t> held = lines_[buffer];
    lines_[buffer] = line;
    if (!fetch) {
        cycles += model_.cfg.ram_ws;
    }
    // (what a fetch's miss takes depends on CostState: CostModel::uncached_fetch_miss)
    if (!held || (fetch && *held != line && model_.cfg.uncached_fold)) {
        charge.checks.push_back({.buffer = buffer, .line = line, .wait_cycles = model_.cfg.flash_ws, .fetch = fetch});
    } else if (*held != line) {
        cycles += model_.cfg.flash_ws;
        (fetch ? charge.static_part.flash_fetch_off_page : charge.static_part.flash_data_off_page)++;
    }
}

const uint8_t* CostAnalysis::presence_of(uint32_t address) const {
    if (address < model_.cfg.flash_end) {
        return model_.flash_presence() + (address >> cache::kLineShift);
    }
    return model_.ram_presence() + ((address - model_.cfg.ram_lo) >> cache::kLineShift);
}

}  // namespace sim::mcore::jit
