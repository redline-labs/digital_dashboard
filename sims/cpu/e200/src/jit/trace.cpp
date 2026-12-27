#include "jit/trace.h"

#include <algorithm>

namespace sim::e200::jit {

namespace {

// Long: a function and what it calls, or a small loop several times over. Short: what is left before a limit is on
// average half of one, interpreted.
constexpr size_t max_steps(Tier tier) {
    return tier == Tier::Long ? 96 : 8;
}

// What always goes elsewhere, or stops the core, or changes what every trace was made for: a path ends with it.
bool ends_path(const Insn& in) {
    switch (in.op) {
        case Op::Illegal: case Op::Count_: case Op::Sc: case Op::Rfi: case Op::Rfci: case Op::Rfdi: case Op::Rfmci:
        case Op::Wait: case Op::Tlbwe: case Op::Tlbivax:
            return true;
        case Op::Mtspr:
            return in.spr == spr::kPid0;
        case Op::Addi: case Op::Addis: case Op::Addic: case Op::AddicRc: case Op::Subfic: case Op::Mulli:
        case Op::Add: case Op::Addc: case Op::Adde: case Op::Addme: case Op::Addze: case Op::Subf: case Op::Subfc:
        case Op::Subfe: case Op::Subfme: case Op::Subfze: case Op::Neg: case Op::Mullw: case Op::Mulhw:
        case Op::Mulhwu: case Op::Divw: case Op::Divwu: case Op::AndiRc: case Op::AndisRc: case Op::Ori:
        case Op::Oris: case Op::Xori: case Op::Xoris: case Op::And: case Op::Andc: case Op::Or: case Op::Orc:
        case Op::Xor: case Op::Nand: case Op::Nor: case Op::Eqv: case Op::Extsb: case Op::Extsh: case Op::Cntlzw:
        case Op::Rlwinm: case Op::Rlwnm: case Op::Rlwimi: case Op::Slw: case Op::Srw: case Op::Sraw: case Op::Srawi:
        case Op::Cmp: case Op::Cmpi: case Op::Cmpl: case Op::Cmpli: case Op::B: case Op::Bc: case Op::Bclr: case Op::Bcctr: case Op::Mcrf:
        case Op::Crand: case Op::Crandc: case Op::Creqv: case Op::Crnand: case Op::Crnor: case Op::Cror:
        case Op::Crorc: case Op::Crxor: case Op::Mfcr: case Op::Mtcrf: case Op::Mcrxr: case Op::Isel: case Op::Lbz:
        case Op::Lbzu: case Op::Lbzx: case Op::Lbzux: case Op::Lhz: case Op::Lhzu: case Op::Lhzx: case Op::Lhzux:
        case Op::Lha: case Op::Lhau: case Op::Lhax: case Op::Lhaux: case Op::Lwz: case Op::Lwzu: case Op::Lwzx:
        case Op::Lwzux: case Op::Stb: case Op::Stbu: case Op::Stbx: case Op::Stbux: case Op::Sth: case Op::Sthu:
        case Op::Sthx: case Op::Sthux: case Op::Stw: case Op::Stwu: case Op::Stwx: case Op::Stwux: case Op::Lhbrx:
        case Op::Lwbrx: case Op::Sthbrx: case Op::Stwbrx: case Op::Lmw: case Op::Stmw: case Op::Lwarx:
        case Op::StwcxRc: case Op::Tw: case Op::Twi: case Op::Mfspr: case Op::Mfmsr: case Op::Mtmsr: case Op::Wrtee:
        case Op::Wrteei: case Op::Isync: case Op::Msync: case Op::Mbar: case Op::CacheNop: case Op::Dcbz:
        case Op::Tlbre: case Op::Tlbsx: case Op::Tlbsync: case Op::Efsadd: case Op::Efssub: case Op::Efsmul:
        case Op::Efsdiv: case Op::Efsabs: case Op::Efsnabs: case Op::Efsneg: case Op::Efscmpgt: case Op::Efscmplt:
        case Op::Efscmpeq: case Op::Efststgt: case Op::Efststlt: case Op::Efststeq: case Op::Efscfsi:
        case Op::Efscfui: case Op::Efscfsf: case Op::Efscfuf: case Op::Efsctsi: case Op::Efsctui: case Op::Efsctsiz:
        case Op::Efsctuiz: case Op::Efsctsf: case Op::Efsctuf:
            return false;
    }
    return true;
}

}  // namespace

Path select_path(const Fetch& fetch, std::span<const uint8_t> bias, uint32_t head, Tier tier) {
    const size_t max = max_steps(tier);
    Path path;
    struct Frame {
        uint32_t return_to;
        size_t caller_start;
    };
    std::vector<Frame> calls;  // the path is inside these
    size_t frame_start = 0;    // the step the current function's part of the path began at
    size_t round = 0;          // steps from the head back to it, once there
    uint32_t pc = head;

    while (path.steps.size() < max) {
        const std::optional<Fetched> fetched = fetch(pc);
        if (!fetched) {
            break;
        }
        const Insn& in = fetched->insn;
        if (std::ranges::find(path.pages, fetched->page) == path.pages.end()) {
            path.pages.push_back(fetched->page);
        }
        Step step{.pc = pc, .insn = in, .to = pc + 4};
        if (ends_path(in)) {
            path.steps.push_back(step);
            pc += 4;
            break;
        }
        const bool likely = !conditional(in) || bias[bias_index(pc)] >= 0x80;
        const uint32_t target = in.has(flag::kAa) ? uint32_t(in.imm) : pc + uint32_t(in.imm);
        const auto enter_function = [&] {
            if (in.has(flag::kLk)) {
                calls.push_back({pc + 4, frame_start});
                frame_start = path.steps.size() + 1;
            }
        };
        if (in.op == Op::B) {
            step.to = target;
            enter_function();
        } else if (two_conditions(in)) {
            // (interpreted: the path goes on where it is not taken)
        } else if (in.op == Op::Bc) {
            if (conditional(in)) {
                step.flow = likely ? Flow::Taken : Flow::NotTaken;
            }
            if (likely) {
                step.to = target;
                enter_function();
            }
        } else if (in.op == Op::Bclr || in.op == Op::Bcctr) {
            if (!likely) {
                step.flow = Flow::NotTaken;
            } else if (in.op == Op::Bclr && !in.has(flag::kLk) && !calls.empty()) {
                step.flow = Flow::Return;
                step.to = calls.back().return_to;
                frame_start = calls.back().caller_start;
                calls.pop_back();
            } else {
                step.flow = Flow::Dynamic;
            }
        }
        path.steps.push_back(step);
        if (step.flow == Flow::Dynamic) {
            path.ends_dynamic = true;
            return path;
        }
        const bool jumped = step.to != pc + 4;
        pc = step.to;
        if (pc == head && calls.empty()) {
            // a loop: as often as it fits, so that what its rounds have in common is done once
            if (round == 0) {
                round = path.steps.size();
            }
            if (path.steps.size() + round > max) {
                break;
            }
            continue;
        }
        // Around a loop inside the path: that one gets a trace of its own. A function called twice is on the path
        // twice, so only the steps since its call count; and once the path has come round, all of it has been seen.
        const auto from = path.steps.begin() + std::ptrdiff_t(std::min(frame_start, path.steps.size()));
        if (round == 0 && jumped && std::any_of(from, path.steps.end(), [pc](const Step& s) { return s.pc == pc; })) {
            break;
        }
    }
    path.next = pc;
    return path;
}

}  // namespace sim::e200::jit
