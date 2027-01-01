#include "mcore/code_scan.h"

#include <algorithm>
#include <array>
#include <optional>

#include "mcore/decode.h"

namespace sim::mcore {

namespace {

// What an instruction word is to CostModel::fill_busy: jmpi and jsri are both.
constexpr uint8_t kAccessesData = 1;
constexpr uint8_t kChangesFlow = 2;

const std::array<uint8_t, 0x10000>& instruction_classes() {
    static const std::array<uint8_t, 0x10000> classes = [] {
        std::array<uint8_t, 0x10000> table{};
        for (uint32_t word = 0; word < table.size(); word++) {
            switch (decode(uint16_t(word), 0).op) {
                case Op::Ld:
                case Op::Ldh:
                case Op::Ldb:
                case Op::St:
                case Op::Sth:
                case Op::Stb:
                case Op::Lrw:
                case Op::Ldm:
                case Op::Stm:
                case Op::Ldq:
                case Op::Stq:
                    table[word] = kAccessesData;
                    break;
                case Op::Jmpi:
                case Op::Jsri:
                    table[word] = kAccessesData | kChangesFlow;
                    break;
                case Op::Bt:
                case Op::Bf:
                case Op::Br:
                case Op::Bsr:
                case Op::Jmp:
                case Op::Jsr:
                case Op::Rte:
                case Op::Rfi:
                case Op::Trap:
                case Op::Bkpt:
                case Op::Unsupported:  // for its exception
                    table[word] = kChangesFlow;
                    break;
                case Op::Undecoded: case Op::Sync: case Op::Stop: case Op::Wait: case Op::Doze: case Op::Idly4:
                case Op::Mvc: case Op::Mvcv: case Op::Dect: case Op::Decf: case Op::Inct: case Op::Incf: case Op::Ff1:
                case Op::Brev: case Op::Dispatch: case Op::Xtrb: case Op::Zextb: case Op::Sextb: case Op::Zexth:
                case Op::Sexth: case Op::Declt: case Op::Tstnbz: case Op::Decgt: case Op::Decne: case Op::Clrt:
                case Op::Clrf: case Op::Abs: case Op::Not: case Op::Movt: case Op::Mult: case Op::Subu: case Op::Addc:
                case Op::Subc: case Op::Movf: case Op::Lsr: case Op::Cmphs: case Op::Cmplt: case Op::Tst:
                case Op::Cmpne: case Op::Mfcr: case Op::Psrclr: case Op::Psrset: case Op::Mov: case Op::Bgenr:
                case Op::Rsub: case Op::Ixw: case Op::And: case Op::Xor: case Op::Mtcr: case Op::Asr: case Op::Lsl:
                case Op::Addu: case Op::Ixh: case Op::Or: case Op::Andn: case Op::Addi: case Op::Cmplti: case Op::Subi:
                case Op::Rsubi: case Op::Cmpnei: case Op::Bmaski: case Op::Divu: case Op::Andi: case Op::Bclri:
                case Op::Bgeni: case Op::Divs: case Op::Bseti: case Op::Btsti: case Op::Xsr: case Op::Rotli:
                case Op::Asrc: case Op::Asri: case Op::Lslc: case Op::Lsli: case Op::Lsrc: case Op::Lsri: case Op::Movi:
                case Op::Mulsh: case Op::Loopt: case Op::Count_:
                    break;
            }
        }
        return table;
    }();
    return classes;
}

// CostModel::fill_busy from the code that `bytes_at` gives.
template <typename BytesAt>
uint32_t scan_fill_busy(uint32_t pc, uint32_t window, BytesAt bytes_at) {
    const std::array<uint8_t, 0x10000>& classes = instruction_classes();
    uint32_t wait = 0;

    for (uint32_t n = 0; n < window; n++) {
        const uint32_t at = pc + 2 * n;
        if ((at ^ pc) >> cache::kLineShift) {
            break;
        }

        const uint8_t* bytes = bytes_at(at);
        if (bytes == nullptr) {
            break;
        }

        const uint8_t kind = classes[uint32_t(bytes[0]) << 8 | bytes[1]];
        wait += (kind & kAccessesData) ? window - n : 0;
        if (kind & kChangesFlow) {
            break;
        }
    }

    return wait;
}

}  // namespace

CodeScan::CodeScan(const std::vector<uint8_t>& code, const MemoryMap& memory, CostModel& cost)
    : code_(code), memory_(memory), cost_(cost) {
    cost.code_scan = &CodeScan::fill_busy;
    cost.code_accesses = &CodeScan::accesses_data;
    cost.code_read_neighbours = &CodeScan::read_neighbours;
    cost.code_reads = &CodeScan::reads;
    cost.code_alu_dest = &CodeScan::alu_dest;
    cost.code_loops_back = &CodeScan::loops_back;
    cost.code_flow = &CodeScan::first_flow;
    cost.code_context = this;
    plans_.reserve(kMaxPlans);  // the model keeps a pointer to them
    reset();
}

void CodeScan::reset() {
    plan_at_.assign(code_.size() / 2, CostModel::kPlanUnread);
    plans_.clear();
    index_of_.clear();
    cost_.plan_table = plans_.data();
    cost_.busy_table = plan_at_.data();
    // Up to a line before the end, past which a window could reach. There the model asks.
    cost_.busy_table_halfwords = uint32_t(code_.size() >= kLineBytes ? (code_.size() - kLineBytes) / 2 : 0);
}

// The plan of a fill at pc as in CostModel::plan_table: the busy waits, in sequence in bits 3:0 and after a jump in
// 7:4, and the plan above. kUnkept if a wait does not fit.
uint32_t CodeScan::plan_of(uint32_t pc) const {
    const auto bytes_at = [&](uint32_t at) { return this->bytes_at(at); };
    const uint32_t in_sequence = scan_fill_busy(pc, cost_.cfg.fill_busy_ws, bytes_at);
    const uint32_t after_jump = scan_fill_busy(pc, cost_.cfg.fill_busy_target_ws, bytes_at);
    const CostModel& model = cost_;
    const CostConfig& config = model.cfg;
    const std::array<uint8_t, 0x10000>& classes = instruction_classes();
    const uint32_t line = pc >> cache::kLineShift;
    const uint32_t next = (line + 1) << cache::kLineShift;
    const uint32_t offset = pc & (cache::kLineBytes - 1);

    // The line's first change of flow.
    bool changes = false;
    uint32_t before = 0;
    bool to_next = false;
    bool own_line = false;
    bool target_there = false;
    for (uint32_t at = pc & ~1u, n = 0; ((at ^ pc) >> cache::kLineShift) == 0; at += 2, n++) {
        const uint8_t* bytes = bytes_at(at);
        if (bytes == nullptr) {
            break;
        }

        const uint16_t word = uint16_t(uint32_t(bytes[0]) << 8 | bytes[1]);
        if (classes[word] & kChangesFlow) {
            const Insn insn = decode(word, at);
            const bool relative = insn.op == Op::Br || insn.op == Op::Bsr || insn.op == Op::Bt || insn.op == Op::Bf;
            changes = true;
            before = n;
            // A register's target counts as in the next line's flash line: measured forwards, 7 % short for a jump
            // backwards.
            target_there = !relative || model.flash_line_of(insn.imm) == model.flash_line_of(next);
            to_next = relative && (insn.imm >> cache::kLineShift) == line + 1;
            own_line = relative && (insn.imm >> cache::kLineShift) == line;
            break;
        }
    }

    // The prefetch starts k - 1 instructions after pc, k being those before byte prefetch_from.
    const uint32_t reach = changes ? offset + 2 * before : cache::kLineBytes;
    const bool prefetch = reach >= config.prefetch_from && !to_next && model.cacheable(next);
    const int32_t start =
        std::max(0, (offset >= config.prefetch_from ? 0 : int32_t((config.prefetch_from - offset) / 2)) - 1);
    const bool other_flash_line =
        next < config.flash_end && model.flash_line_of(next) != model.flash_line_of(pc) && !(changes && target_there);
    const int32_t length = int32_t(config.prefetch_ws + (other_flash_line ? config.flash_ws : 0));

    // What the bus still has to do at the change of flow, or at the line's end without one: its own fill or the
    // prefetch, less the instructions and the busy wait up to there.
    const int32_t entry = int32_t((cache::kLineBytes - offset) / 2);
    const int32_t own = int32_t(config.fill_flow_ws);
    const int32_t target_less = changes ? int32_t(before) + int32_t(after_jump) : entry;
    const int32_t sequence_less = changes ? int32_t(before) + int32_t(in_sequence) : entry;
    const auto nibble = [](int32_t v) { return uint32_t(std::clamp(v, 0, int32_t(CostModel::kPlanNibble))); };
    uint32_t plan = nibble(own - target_less) |
                    nibble(std::max(own, start) + length - target_less) << CostModel::kPlanTargetPrefetchShift |
                    nibble(sequence_less) << CostModel::kPlanBeforeShift |
                    uint32_t(std::min(start, int32_t(CostModel::kPlanStartMask))) << CostModel::kPlanStartShift |
                    CostModel::kPlanRead;
    plan |= other_flash_line ? CostModel::kPlanOtherFlashLine : 0;
    plan |= prefetch ? CostModel::kPlanPrefetch : 0;
    plan |= changes ? CostModel::kPlanChanges : 0;
    plan |= own_line ? CostModel::kPlanOwnLine : 0;

    const bool kept = in_sequence <= CostModel::kBusyNibble && after_jump <= CostModel::kBusyNibble;
    return (kept ? in_sequence | after_jump << CostModel::kBusyNibbleBits : kUnkept) | plan
                                                                                               << CostModel::kPlanShift;
}

// The same, kept for each halfword of the code view. A plan that does not fit, or finds no room in the table, is worked
// out each time.
uint32_t CodeScan::kept_plan(uint32_t pc) {
    const uint32_t halfword = pc >> 1;
    const bool keepable = halfword < plan_at_.size() && pc + kLineBytes <= code_.size();
    if (keepable && plan_at_[halfword] != CostModel::kPlanUnread) [[likely]] {
        return plans_[plan_at_[halfword]];
    }

    const uint32_t plan = plan_of(pc);
    if (!keepable || (plan & kUnkept) != 0) {
        return plan;
    }

    const auto found = index_of_.find(plan);
    if (found != index_of_.end()) {
        plan_at_[halfword] = found->second;
    } else if (plans_.size() < kMaxPlans) {
        plan_at_[halfword] = uint16_t(plans_.size());
        index_of_.emplace(plan, uint16_t(plans_.size()));
        plans_.push_back(plan);
    }

    return plan;
}

// CostModel::code_scan
uint32_t CodeScan::fill_busy(const void* context, uint32_t pc, uint32_t window) {
    CodeScan& scan = *const_cast<CodeScan*>(static_cast<const CodeScan*>(context));
    const CostConfig& config = scan.cost_.cfg;
    const uint32_t plan = scan.kept_plan(pc);
    if ((plan & kUnkept) == 0) {
        if (window == config.fill_busy_ws) {
            return plan & CostModel::kBusyNibble;
        }

        if (window == config.fill_busy_target_ws) {
            return (plan >> CostModel::kBusyNibbleBits) & CostModel::kBusyNibble;
        }
    }

    return scan_fill_busy(pc, window, [&](uint32_t at) {
        return scan.bytes_at(at);
    });
}

// CostModel::code_accesses
bool CodeScan::accesses_data(const void* context, uint32_t from, uint32_t to) {
    const CodeScan& scan = *static_cast<const CodeScan*>(context);
    const std::array<uint8_t, 0x10000>& classes = instruction_classes();
    for (uint32_t at = from & ~1u; at < to; at += 2) {
        const uint8_t* bytes = scan.bytes_at(at);
        if (bytes != nullptr && (classes[uint32_t(bytes[0]) << 8 | bytes[1]] & kAccessesData)) {
            return true;
        }
    }

    return false;
}

// CostModel::code_loops_back
bool CodeScan::loops_back(const void* context, uint32_t pc, uint32_t line_bytes) {
    const CodeScan& scan = *static_cast<const CodeScan*>(context);
    const std::array<uint8_t, 0x10000>& classes = instruction_classes();
    const uint32_t line = pc / line_bytes;
    for (uint32_t at = (pc & ~1u) + 2; at / line_bytes == line; at += 2) {
        const uint8_t* bytes = scan.bytes_at(at);
        if (bytes == nullptr) {
            return false;
        }

        const uint16_t word = uint16_t(uint32_t(bytes[0]) << 8 | bytes[1]);
        if (classes[word] & kChangesFlow) {
            const Insn insn = decode(word, at);
            const bool relative = insn.op == Op::Br || insn.op == Op::Bt || insn.op == Op::Bf;
            return relative && insn.imm <= pc && insn.imm / line_bytes == line;
        }
    }

    return false;
}

// CostModel::code_reads. An instruction that only writes its x operand does not read it.
bool CodeScan::reads(const void* context, uint32_t pc, uint32_t reg) {
    const CodeScan& scan = *static_cast<const CodeScan*>(context);
    const uint8_t* bytes = scan.bytes_at(pc);
    if (bytes == nullptr) {
        return false;
    }

    const Insn insn = decode(uint16_t(uint32_t(bytes[0]) << 8 | bytes[1]), pc);
    switch (insn.op) {
        case Op::Lrw:
        case Op::Movi:
        case Op::Bgeni:
        case Op::Bmaski:
        case Op::Br:
        case Op::Bsr:
        case Op::Bt:
        case Op::Bf:
        case Op::Jmpi:
        case Op::Jsri:
            return false;
        case Op::Undecoded: case Op::Unsupported: case Op::Bkpt: case Op::Sync: case Op::Rte: case Op::Rfi:
        case Op::Stop: case Op::Wait: case Op::Doze: case Op::Idly4: case Op::Trap: case Op::Mvc: case Op::Mvcv:
        case Op::Ldq: case Op::Stq: case Op::Ldm: case Op::Stm: case Op::Dect: case Op::Decf: case Op::Inct:
        case Op::Incf: case Op::Jmp: case Op::Jsr: case Op::Ff1: case Op::Brev: case Op::Dispatch: case Op::Xtrb:
        case Op::Zextb: case Op::Sextb: case Op::Zexth: case Op::Sexth: case Op::Declt: case Op::Tstnbz: case Op::Decgt:
        case Op::Decne: case Op::Clrt: case Op::Clrf: case Op::Abs: case Op::Not: case Op::Movt: case Op::Mult:
        case Op::Subu: case Op::Addc: case Op::Subc: case Op::Movf: case Op::Lsr: case Op::Cmphs: case Op::Cmplt:
        case Op::Tst: case Op::Cmpne: case Op::Mfcr: case Op::Psrclr: case Op::Psrset: case Op::Mov: case Op::Bgenr:
        case Op::Rsub: case Op::Ixw: case Op::And: case Op::Xor: case Op::Mtcr: case Op::Asr: case Op::Lsl:
        case Op::Addu: case Op::Ixh: case Op::Or: case Op::Andn: case Op::Addi: case Op::Cmplti: case Op::Subi:
        case Op::Rsubi: case Op::Cmpnei: case Op::Divu: case Op::Andi: case Op::Bclri: case Op::Divs: case Op::Bseti:
        case Op::Btsti: case Op::Xsr: case Op::Rotli: case Op::Asrc: case Op::Asri: case Op::Lslc: case Op::Lsli:
        case Op::Lsrc: case Op::Lsri: case Op::Mulsh: case Op::Loopt: case Op::Ld: case Op::St: case Op::Ldb:
        case Op::Stb: case Op::Ldh: case Op::Sth: case Op::Count_:
            return insn.x == reg || insn.y == reg;
    }
    return false;
}

// CostModel::code_alu_dest
uint32_t CodeScan::alu_dest(const void* context, uint32_t pc) {
    const CodeScan& scan = *static_cast<const CodeScan*>(context);
    const uint8_t* bytes = scan.bytes_at(pc);
    if (bytes == nullptr) {
        return CostModel::kNoRegister;
    }

    return CostModel::alu_dest(decode(uint16_t(uint32_t(bytes[0]) << 8 | bytes[1]), pc));
}

// CostModel::code_read_neighbours. A load or store is independent if no lrw or load among the three instructions before
// it wrote its base.
uint32_t CodeScan::read_neighbours(const void* context, uint32_t first, uint32_t second) {
    const CodeScan& scan = *static_cast<const CodeScan*>(context);
    const auto insn_at = [&](uint32_t at) -> std::optional<Insn> {
        const uint8_t* bytes = scan.bytes_at(at);
        if (bytes == nullptr) {
            return std::nullopt;
        }

        return decode(uint16_t(uint32_t(bytes[0]) << 8 | bytes[1]), at);
    };
    const auto is_lrw = [&](uint32_t at) {
        const std::optional<Insn> insn = insn_at(at);
        return insn && insn->op == Op::Lrw;
    };
    const auto independent = [&](uint32_t at) {
        const std::optional<Insn> insn = insn_at(at);
        const bool access = insn && (insn->op == Op::Ld || insn->op == Op::Ldh || insn->op == Op::Ldb ||
                                     insn->op == Op::St || insn->op == Op::Sth || insn->op == Op::Stb);
        if (!access) {
            return false;
        }

        for (uint32_t back = 1; back <= 3; back++) {
            const std::optional<Insn> earlier = insn_at(at - 2 * back);
            const bool reads = earlier && (earlier->op == Op::Lrw || earlier->op == Op::Ld || earlier->op == Op::Ldh ||
                                           earlier->op == Op::Ldb);
            if (reads && earlier->x == insn->y) {
                return false;
            }
        }

        return true;
    };

    // Two in a row count only alone: in a longer run they save no more.
    if (!is_lrw(first) || !is_lrw(second) || (second - first == 2 && (is_lrw(first - 2) || is_lrw(second + 2)))) {
        return 0;
    }

    uint32_t found = CostModel::kBothLrw;
    if (independent(first - 2)) {
        found |= CostModel::kAccessBefore;
        if (is_lrw(first - 4)) {
            found |= CostModel::kChained;
        }
    }

    if (second - first == 2 && !is_lrw(second + 4) && is_lrw(second + 6)) {
        found |= CostModel::kLrwAfter;
    }

    if (second - first == 4 && independent(first + 2)) {
        found |= CostModel::kAccessBetween;
    }

    return found;
}

// CostModel::code_flow
uint32_t CodeScan::first_flow(const void* context, uint32_t pc) {
    CodeScan& scan = *const_cast<CodeScan*>(static_cast<const CodeScan*>(context));
    return scan.kept_plan(pc) >> CostModel::kPlanShift;
}

// A plan depends on the code up to its line's end.
void CodeScan::forget(uint32_t address, uint32_t end) {
    const uint32_t first = address >= kLineBytes ? (address - kLineBytes) >> 1 : 0;
    const uint32_t last = std::min<uint32_t>((end + 1) >> 1, uint32_t(plan_at_.size()));
    for (uint32_t halfword = first; halfword < last; halfword++) {
        plan_at_[halfword] = CostModel::kPlanUnread;
    }
}

}  // namespace sim::mcore
