#include "armv7/profile.h"

#include <algorithm>
#include <cstdio>

namespace sim::armv7 {

BranchKind indirect_kind(const Insn& in) {
    switch (in.op) {
        case Op::BlxReg:
            return BranchKind::Call;
        case Op::Bx:
            return in.rm == 14 ? BranchKind::Return : BranchKind::Jump;
        case Op::Tbb: case Op::Tbh:
            return BranchKind::Jump;
        case Op::Ldr:
            if (in.rd != 15) {
                return BranchKind::None;
            }
            return in.rn == 13 ? BranchKind::Return : BranchKind::Jump;
        case Op::Ldm:
            if ((in.reglist & 0x8000) == 0 || in.has(flag::kReturn)) {
                return BranchKind::None;
            }
            return in.rn == 13 ? BranchKind::Return : BranchKind::Jump;
        // An ALU write to the PC; with S (SUBS pc, lr) it is an exception return.
        case Op::And: case Op::Eor: case Op::Sub: case Op::Rsb: case Op::Add: case Op::Adc: case Op::Sbc:
        case Op::Rsc: case Op::Orr: case Op::Mov: case Op::Bic: case Op::Mvn: case Op::Orn:
            if (in.rd != 15 || in.has(flag::kS) || in.has(flag::kReturn)) {
                return BranchKind::None;
            }
            if (in.op == Op::Mov && !in.has(flag::kImm) && in.rm == 14 && in.shift_n == 0 && in.shift_type == kLsl) {
                return BranchKind::Return;
            }
            return BranchKind::Jump;
        // direct branches, exception returns, and everything that does not branch
        case Op::B: case Op::Bl: case Op::BlxImm: case Op::Cbz: case Op::Cbnz: case Op::It: case Op::Rfe:
        case Op::Undefined: case Op::Tst: case Op::Teq: case Op::Cmp: case Op::Cmn: case Op::Movw: case Op::Movt:
        case Op::Mul: case Op::Mla: case Op::Mls: case Op::Umull: case Op::Umlal: case Op::Smull: case Op::Smlal:
        case Op::Umaal: case Op::Smulxy: case Op::Smlaxy: case Op::Smulwy: case Op::Smlawy: case Op::Smlalxy:
        case Op::Smuad: case Op::Smusd: case Op::Smlad: case Op::Smlsd: case Op::Smlald: case Op::Smlsld:
        case Op::Smmul: case Op::Smmla: case Op::Smmls: case Op::Qadd: case Op::Qsub: case Op::Qdadd:
        case Op::Qdsub: case Op::Ssat: case Op::Usat: case Op::Ssat16: case Op::Usat16: case Op::Parallel:
        case Op::Clz: case Op::Rev: case Op::Rev16: case Op::Revsh: case Op::Rbit: case Op::Sel: case Op::Usad8:
        case Op::Usada8: case Op::Pkhbt: case Op::Pkhtb: case Op::Sxtb: case Op::Sxth: case Op::Sxtb16:
        case Op::Uxtb: case Op::Uxth: case Op::Uxtb16: case Op::Bfc: case Op::Bfi: case Op::Sbfx: case Op::Ubfx:
        case Op::Ldrb: case Op::Ldrh: case Op::Ldrsb: case Op::Ldrsh: case Op::Ldrd: case Op::Str: case Op::Strb:
        case Op::Strh: case Op::Strd: case Op::Stm: case Op::Ldrex: case Op::Ldrexb: case Op::Ldrexh:
        case Op::Ldrexd: case Op::Strex: case Op::Strexb: case Op::Strexh: case Op::Strexd: case Op::Clrex:
        case Op::Swp: case Op::Swpb: case Op::Pld: case Op::Pli: case Op::Mrs: case Op::Msr: case Op::Cps:
        case Op::Srs: case Op::Setend: case Op::Svc: case Op::Bkpt: case Op::Smc: case Op::Nop: case Op::Yield:
        case Op::Wfe: case Op::Wfi: case Op::Sev: case Op::Dmb: case Op::Dsb: case Op::Isb: case Op::Mcr:
        case Op::Mrc: case Op::Mcrr: case Op::Mrrc: case Op::VLdr: case Op::VStr: case Op::VLdm: case Op::VStm:
        case Op::VMovCoreS: case Op::VMovCoreD: case Op::VMovCore2S: case Op::VMovCoreScalar:
        case Op::VMovScalarCore: case Op::VMrs: case Op::VMsr: case Op::VMla: case Op::VMls: case Op::VNmla:
        case Op::VNmls: case Op::VNmul: case Op::VMul: case Op::VAdd: case Op::VSub: case Op::VDiv:
        case Op::VMovImm: case Op::VMovReg: case Op::VAbs: case Op::VNeg: case Op::VSqrt: case Op::VCmp:
        case Op::VCmpe: case Op::VCvtFF: case Op::VCvtToFloat: case Op::VCvtToInt: case Op::VCvtFixed:
        case Op::VCvtHalf: case Op::NeonThreeSame: case Op::NeonThreeDiff: case Op::NeonScalar: case Op::NeonShift:
        case Op::NeonMisc: case Op::NeonImm: case Op::NeonExt: case Op::NeonTbl: case Op::NeonDup:
        case Op::NeonLdStMulti: case Op::NeonLdStLane: case Op::NeonLdStAll: case Op::Count_:
            return BranchKind::None;
    }
    return BranchKind::None;
}

const char* branch_kind_name(BranchKind kind) {
    switch (kind) {
        case BranchKind::None: return "none";
        case BranchKind::Call: return "call";
        case BranchKind::Jump: return "jump";
        case BranchKind::Return: return "return";
    }
    return "?";
}

Profile::Page* Profile::new_page() {
    storage_.push_back(std::make_unique<Page>());
    return storage_.back().get();
}

void Profile::branch(uint32_t site, bool thumb, uint32_t target, BranchKind kind) {
    if (kind == BranchKind::Return) {
        returns_++;
        return;
    }
    Edge& e = edges_[uint64_t(site) << 32 | target];
    e.count++;
    e.kind = kind;
    e.thumb = thumb;
}

void Profile::clear() {
    pages_->fill(nullptr);
    storage_.clear();
    edges_.clear();
    returns_ = 0;
}

uint64_t Profile::bytes() const {
    uint64_t n = 0;
    for (const auto& p : storage_) {
        n += 4 * p->arm.count() + 2 * p->thumb.count();
    }
    return n;
}

void Profile::write(std::ostream& out) const {
    char line[96];
    // A run is consecutive marks: every 4 bytes for ARM, every halfword for Thumb.
    for (const bool thumb : {false, true}) {
        const uint32_t step = thumb ? 2 : 4;
        bool open = false;
        uint32_t start = 0, last = 0;
        auto close = [&] {
            if (open) {
                std::snprintf(line, sizeof line, "R\t%08x\t%08x\t%s\n", start, last + step, thumb ? "thumb" : "arm");
                out << line;
                open = false;
            }
        };
        for (size_t page = 0; page < pages_->size(); ++page) {
            const Page* p = (*pages_)[page];
            if (!p) {
                close();
                continue;
            }
            const auto& bits = thumb ? p->thumb : p->arm;
            for (uint32_t h = 0; h < 2048; ++h) {
                if (!bits.test(h)) {
                    continue;
                }
                const uint32_t pc = uint32_t(page << 12) | (h << 1);
                if (open && pc - last == step) {
                    last = pc;
                    continue;
                }
                close();
                open = true;
                start = last = pc;
            }
        }
        close();
    }
    std::vector<std::pair<uint64_t, Edge>> edges(edges_.begin(), edges_.end());
    std::sort(edges.begin(), edges.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [key, e] : edges) {
        std::snprintf(line, sizeof line, "E\t%08x\t%08x\t%s\t%llu\t%s\n", uint32_t(key >> 32), uint32_t(key),
                      branch_kind_name(e.kind), static_cast<unsigned long long>(e.count), e.thumb ? "thumb" : "arm");
        out << line;
    }
}

}  // namespace sim::armv7
