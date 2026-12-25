#include "c166/recorder.h"

#include <algorithm>
#include <tuple>

#include "c166/cpu.h"

namespace sim::c166 {

namespace {

// What an instruction can do to the program's course that is worth a note.
enum class Course : uint8_t { On, Conditional, IndirectCall, IndirectJump, Return };

Course course_of(const Insn& in) {
    switch (in.op) {
        case Op::Calli:
            return Course::IndirectCall;
        case Op::Jmpi:
            return Course::IndirectJump;
        case Op::Ret: case Op::Rets: case Op::Retp:
            return Course::Return;
        case Op::Jmpr: case Op::Jmpa: case Op::Calla:
            return in.cc == cc::kUc ? Course::On : Course::Conditional;
        case Op::Jb: case Op::Jbc: case Op::Jnb: case Op::Jnbs:
            return Course::Conditional;
        // Where these go is in the code, or, for RETI, wherever the interrupt came
        case Op::Jmps: case Op::Callr: case Op::Calls: case Op::Pcall: case Op::Trap: case Op::Reti:
        case Op::Illegal: case Op::Mac: case Op::Add: case Op::Addc: case Op::Sub: case Op::Subc: case Op::Cmp:
        case Op::Xor: case Op::And: case Op::Or: case Op::Mov: case Op::MovBz: case Op::MovBs: case Op::Neg:
        case Op::Cpl: case Op::CmpAdd: case Op::Shl: case Op::Shr: case Op::Rol: case Op::Ror: case Op::Ashr:
        case Op::Mul: case Op::Mulu: case Op::Div: case Op::Divu: case Op::Divl: case Op::Divlu: case Op::Prior:
        case Op::Bclr: case Op::Bset: case Op::Bmov: case Op::Bmovn: case Op::Band: case Op::Bor: case Op::Bxor:
        case Op::Bcmp: case Op::Bfld: case Op::Push: case Op::Pop: case Op::Scxt: case Op::Ext: case Op::Nop:
        case Op::Idle: case Op::Pwrdn: case Op::Srst: case Op::Srvwdt: case Op::Diswdt: case Op::Enwdt:
        case Op::Einit: case Op::Sbrk:
            return Course::On;
    }
    return Course::On;
}

}  // namespace

void Recorder::executed(const Core& core, uint32_t pc, const Insn& in, uint32_t next) {
    Site& site = site_at(pc);
    site.count++;
    const uint32_t after = (pc & 0xFF'0000) | uint16_t(pc + 2u * in.words);
    const auto went = [&](common::Profile::Way way) {
        Branch& b = branches_[key(pc, next)];
        b.way = way;
        b.count++;
    };
    switch (course_of(in)) {
        case Course::On:
            return;
        case Course::Conditional:
            site.conditional = true;
            site.taken += next != after ? 1U : 0U;
            return;
        case Course::IndirectCall:
        case Course::IndirectJump:
            if (in.cc != cc::kUc) {
                site.conditional = true;
                site.taken += next != after ? 1U : 0U;
            }
            if (in.cc == cc::kUc || next != after) {
                went(in.op == Op::Calli ? common::Profile::Way::Call : common::Profile::Way::Jump);
            }
            return;
        case Course::Return:
            if (call_before(core, next) == Op::Illegal) {
                went(common::Profile::Way::Return);
            }
            return;
    }
}

void Recorder::clear() {
    std::ranges::fill(flash_, Site{});
    elsewhere_.clear();
    accesses_.clear();
    moves_.clear();
    branches_.clear();
}

uint64_t Recorder::instructions() const {
    const auto ran = std::ranges::count_if(flash_, [](const Site& s) { return s.count != 0; });
    return uint64_t(ran) + elsewhere_.size();
}

common::Profile Recorder::profile() const {
    common::Profile out;
    const auto add = [&out](uint32_t at, const Site& s) {
        if (s.count != 0) {
            out.instructions.push_back({at, s.count, s.conditional, s.taken});
        }
    };
    for (uint32_t k = 0; k < kCodeWords; k++) {
        add(kFlashBase + 2 * k, flash_[k]);
    }
    for (const auto& [at, site] : elsewhere_) {
        add(at, site);
    }
    for (const auto& [k, b] : branches_) {
        out.branches.push_back({b.way, uint32_t(k >> 32), uint32_t(k), b.count});
    }
    for (const auto& [k, count] : accesses_) {
        out.accesses.push_back({uint32_t(k >> 32), uint32_t(k >> 8) & 0xFF'FFFF, uint8_t((k >> 1) & 0x7F), (k & 1) != 0, count});
    }
    for (const auto& [k, count] : moves_) {
        out.moves.push_back({uint32_t(k >> 24) & 0xFF'FFFF, uint32_t(k) & 0xFF'FFFF, uint8_t(k >> 48), count});
    }
    std::ranges::sort(out.instructions, {}, &common::Profile::Instruction::at);
    std::ranges::sort(out.branches, {}, [](const auto& b) { return std::tuple(b.from, b.to); });
    std::ranges::sort(out.accesses, {}, [](const auto& a) { return std::tuple(a.from, a.to, a.size, a.write); });
    std::ranges::sort(out.moves, {}, [](const auto& m) { return std::tuple(m.from, m.to, m.size); });
    return out;
}

}  // namespace sim::c166
