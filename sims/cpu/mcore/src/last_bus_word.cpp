#include "last_bus_word.h"

#include <optional>

#include "mcore/cost.h"
#include "mcore/isa.h"
#include "mcore/machine.h"

namespace sim::mcore {

namespace {

constexpr uint32_t kHalfword = 2;
constexpr uint32_t kWord = 4;
constexpr uint32_t kBitsPerByte = 8;
constexpr unsigned kLastRegister = 15;  // ldm's last
// how far back the instructions before the load are looked at (their effect on the fetch ends at a change of flow)
constexpr unsigned kLookBack = 32;

// How far the fetch is ahead of the instruction that runs next, the code uncached. The word
// fetched last, from the one that has that instruction, by its half of the word:
enum class Fetch : uint8_t {
    Steady,    // + 4 in the first half, + 8 in the second: single-cycle instructions
    Ahead,     // + 8 in both: an instruction gave the fetch time for a word more, and it keeps it
    Slowed,    // Ahead, by a slow instruction: an ldm, ldq, stm or stq leaves it so
    Behind,    // + 4 in both, up to the next second half: an access or a branch took a fetch's turn
    Catching,  // + 4 in the first half, then Ahead
    Stalled,   // + 0 in the first half, then Behind: two stores in a row
};

enum class Kind : uint8_t { Plain, Slow, Load, Literal, Store, Multiple, NotTaken };

struct Step {
    Kind kind = Kind::Plain;
    bool after_access = false;  // right after another load, lrw or store
    bool second_half = false;
};

bool second_half(uint32_t pc) {
    return (pc & kHalfword) != 0;
}

std::optional<uint32_t> memory_word(const Machine& machine, uint32_t address) {
    const uint8_t* bytes = machine.mem.direct_read_byte(address & ~(kWord - 1));
    return bytes != nullptr ? std::optional(load_be32(bytes)) : std::nullopt;
}

Insn instruction_at(const Machine& machine, uint32_t pc) {
    const std::optional<uint32_t> word = memory_word(machine, pc);
    return word ? decode(uint16_t(second_half(pc) ? *word : *word >> (2 * kBitsPerByte)), pc) : Insn{};
}

bool is_load(Op op) {
    return op == Op::Ld || op == Op::Ldh || op == Op::Ldb;
}

Kind kind_of(const Machine& machine, const Insn& insn) {
    switch (insn.op) {
        case Op::Ld:
        case Op::Ldh:
        case Op::Ldb:
            return Kind::Load;
        case Op::St:
        case Op::Sth:
        case Op::Stb:
            return Kind::Store;
        case Op::Lrw:
            return Kind::Literal;
        case Op::Ldm:
        case Op::Stm:
        case Op::Ldq:
        case Op::Stq:
            return Kind::Multiple;
        case Op::Divu:
        case Op::Divs:
            return Kind::Slow;
        case Op::Mult:  // (as long as its multiplier is wide: the register's value now)
            return CostModel::multiply_extra(machine.cpu.r[insn.y]) != 0 ? Kind::Slow : Kind::Plain;
        case Op::Bt:
        case Op::Bf:
            return Kind::NotTaken;
        case Op::Undecoded: case Op::Unsupported: case Op::Bkpt: case Op::Sync: case Op::Rte: case Op::Rfi:
        case Op::Stop: case Op::Wait: case Op::Doze: case Op::Idly4: case Op::Trap: case Op::Mvc: case Op::Mvcv:
        case Op::Dect: case Op::Decf: case Op::Inct: case Op::Incf: case Op::Jmp: case Op::Jsr: case Op::Ff1:
        case Op::Brev: case Op::Dispatch: case Op::Xtrb: case Op::Zextb: case Op::Sextb: case Op::Zexth: case Op::Sexth:
        case Op::Declt: case Op::Tstnbz: case Op::Decgt: case Op::Decne: case Op::Clrt: case Op::Clrf: case Op::Abs:
        case Op::Not: case Op::Movt: case Op::Subu: case Op::Addc: case Op::Subc: case Op::Movf: case Op::Lsr:
        case Op::Cmphs: case Op::Cmplt: case Op::Tst: case Op::Cmpne: case Op::Mfcr: case Op::Psrclr: case Op::Psrset:
        case Op::Mov: case Op::Bgenr: case Op::Rsub: case Op::Ixw: case Op::And: case Op::Xor: case Op::Mtcr:
        case Op::Asr: case Op::Lsl: case Op::Addu: case Op::Ixh: case Op::Or: case Op::Andn: case Op::Addi:
        case Op::Cmplti: case Op::Subi: case Op::Rsubi: case Op::Cmpnei: case Op::Bmaski: case Op::Andi: case Op::Bclri:
        case Op::Bgeni: case Op::Bseti: case Op::Btsti: case Op::Xsr: case Op::Rotli: case Op::Asrc: case Op::Asri:
        case Op::Lslc: case Op::Lsli: case Op::Lsrc: case Op::Lsri: case Op::Movi: case Op::Mulsh: case Op::Loopt:
        case Op::Jmpi: case Op::Jsri: case Op::Br: case Op::Bsr: case Op::Count_:
            return Kind::Plain;
    }
    return Kind::Plain;
}

bool is_access(Kind kind) {
    return kind == Kind::Load || kind == Kind::Literal || kind == Kind::Store;
}

// the fetch once the instruction of `step` has run
Fetch after(Fetch fetch, const Step& step) {
    const bool ahead = fetch == Fetch::Ahead || fetch == Fetch::Slowed;

    switch (step.kind) {
        case Kind::Plain:
            if (fetch == Fetch::Behind) {
                return step.second_half ? Fetch::Steady : Fetch::Behind;
            }

            return fetch == Fetch::Catching ? Fetch::Ahead : fetch == Fetch::Stalled ? Fetch::Behind : fetch;
        case Kind::Slow:
            return Fetch::Slowed;
        case Kind::NotTaken:
            return step.second_half ? Fetch::Behind : Fetch::Steady;
        case Kind::Multiple:
            return fetch == Fetch::Slowed ? fetch : step.second_half ? Fetch::Ahead : Fetch::Steady;
        case Kind::Literal:
            return !step.second_half ? Fetch::Steady : ahead ? Fetch::Ahead : Fetch::Behind;
        case Kind::Load:
            if (step.after_access) {
                return step.second_half ? Fetch::Behind : Fetch::Steady;
            }

            return ahead || step.second_half ? Fetch::Ahead : Fetch::Steady;
        case Kind::Store:
            if (step.after_access) {
                return step.second_half ? Fetch::Stalled : Fetch::Behind;
            }

            return step.second_half ? Fetch::Catching : ahead ? Fetch::Ahead : Fetch::Behind;
    }

    return fetch;
}

// The fetch at the load at `pc`: the instructions before it back to the last change of flow, taken as run in sequence.
// (A change of flow's target further back than the core's count of instructions in sequence is not seen.)
Fetch fetch_at(const Machine& machine, uint32_t pc) {
    uint32_t start = pc;

    for (unsigned i = 0; i < kLookBack; i++) {
        const Op op = instruction_at(machine, start - kHalfword).op;

        if (op == Op::Undecoded || (CostModel::changes_flow(op) && op != Op::Bt && op != Op::Bf)) {
            break;
        }

        start -= kHalfword;
    }

    Fetch fetch = second_half(start) ? Fetch::Behind : Fetch::Steady;
    bool after_access = false;

    for (; start != pc; start += kHalfword) {
        const Kind kind = kind_of(machine, instruction_at(machine, start));
        fetch = after(fetch, {kind, after_access, second_half(start)});
        after_access = is_access(kind);
    }

    return fetch;
}

// the bytes from the load's own word to the one fetched last
uint32_t fetched_ahead(Fetch fetch, bool in_second_half) {
    switch (fetch) {
        case Fetch::Steady:
            return in_second_half ? 2 * kWord : kWord;
        case Fetch::Ahead:
        case Fetch::Slowed:
            return 2 * kWord;
        case Fetch::Behind:
        case Fetch::Catching:
            return kWord;
        case Fetch::Stalled:
            return 0;
    }

    return kWord;
}

// The word the load `insn` brought in last, its registers as they are after it; none where that is not known: a
// device's byte or halfword, and an address its own data replaced.
std::optional<uint32_t> loaded_word(const Machine& machine, const Insn& insn) {
    if (insn.op == Op::Ld || insn.op == Op::Lrw) {
        return machine.cpu.r[insn.x];
    }
    if (insn.op == Op::Ldm) {
        return machine.cpu.r[kLastRegister];
    }
    const bool narrow = insn.op == Op::Ldh || insn.op == Op::Ldb;
    return narrow && insn.x != insn.y ? memory_word(machine, machine.cpu.r[insn.y] + insn.imm) : std::nullopt;
}

// The data the bus moved after the last instruction word, when the instruction before the load left it there.
std::optional<uint32_t> data_before(const Machine& machine, uint32_t pc, bool cached) {
    const Insn before = instruction_at(machine, pc - kHalfword);
    const Insn earlier = instruction_at(machine, pc - 2 * kHalfword);
    const bool in_second_half = second_half(pc);

    if (is_load(before.op) || (before.op == Op::Lrw && !cached)) {
        // the load waits for its address, and the fetch goes on meanwhile
        const bool is_address = before.x == instruction_at(machine, pc).y;
        const bool data_last = cached && in_second_half && !is_access(kind_of(machine, earlier));
        return !is_address || data_last ? loaded_word(machine, before) : std::nullopt;
    }

    if (before.op == Op::Ldm) {
        return cached && in_second_half ? loaded_word(machine, before) : std::nullopt;
    }

    const bool earlier_loads = is_load(earlier.op) || earlier.op == Op::Ldm || (earlier.op == Op::Lrw && !cached);
    return kind_of(machine, before) == Kind::Store && earlier_loads ? loaded_word(machine, earlier) : std::nullopt;
}

// The code cached, the bits of the bus a halfword or byte load right before the load at `pc` leaves as the fetch had
// them: all but its own, or none right after another load.
uint32_t lanes_left(const Machine& machine, uint32_t pc) {
    const Insn before = instruction_at(machine, pc - kHalfword);

    if ((before.op != Op::Ldh && before.op != Op::Ldb) || is_load(instruction_at(machine, pc - 2 * kHalfword).op)) {
        return 0;
    }

    const uint32_t bytes = before.op == Op::Ldh ? kHalfword : 1;
    const uint32_t lane = (machine.cpu.r[before.y] + before.imm) & (kWord - 1);
    const uint32_t own = (1u << (bytes * kBitsPerByte)) - 1;
    return ~(own << ((kWord - bytes - lane) * kBitsPerByte));
}

// The code cached: the fetch, from lines the cache holds, is two words ahead, or one just after an access took a turn.
uint32_t cached_ahead(const Machine& machine, uint32_t pc) {
    const Insn before = instruction_at(machine, pc - kHalfword);
    const Kind kind = kind_of(machine, before);
    const Kind earlier = kind_of(machine, instruction_at(machine, pc - 2 * kHalfword));
    const bool after_access = is_access(earlier) || earlier == Kind::Multiple;
    const bool behind = (kind == Kind::Store && !second_half(pc)) ||
                        ((kind == Kind::Literal || kind == Kind::Load) && after_access && !second_half(pc));
    return behind ? kWord : 2 * kWord;
}

}  // namespace

uint32_t last_bus_word(const Machine& machine, uint32_t pc, uint32_t otherwise) {
    const bool cached = machine.cost.code_cached();
    const bool in_second_half = second_half(pc);
    // the instructions run in sequence, the load counted, to 2: 1 at a change of flow's target
    const bool at_target = machine.cost.state.seq <= 1;

    const std::optional<uint32_t> data = at_target ? std::nullopt : data_before(machine, pc, cached);
    const uint32_t other_lanes = data && cached ? lanes_left(machine, pc) : 0;

    if (data && other_lanes == 0) {
        return *data;
    }

    uint32_t ahead = 0;

    if (cached) {
        ahead = at_target ? 2 * kWord : cached_ahead(machine, pc);
        ahead = other_lanes != 0 && !in_second_half ? kWord : ahead;
    } else {
        const Fetch at_start = in_second_half ? Fetch::Behind : Fetch::Steady;
        ahead = fetched_ahead(at_target ? at_start : fetch_at(machine, pc), in_second_half);
    }

    const uint32_t fetched = memory_word(machine, (pc & ~(kWord - 1)) + ahead).value_or(otherwise);
    return (data.value_or(0) & ~other_lanes) | (data ? fetched & other_lanes : fetched);
}

}  // namespace sim::mcore
