#include "c166/recorder.h"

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
    using Way = common::Profile::Way;
    const uint32_t after = (pc & 0xFF'0000) | uint16_t(pc + 2u * in.words);
    switch (course_of(in)) {
        case Course::On:
            ran(pc);
            return;
        case Course::Conditional:
            ran(pc, next != after);
            return;
        case Course::IndirectCall:
        case Course::IndirectJump:
            if (in.cc == cc::kUc) {
                ran(pc);
            } else {
                ran(pc, next != after);
            }
            if (in.cc == cc::kUc || next != after) {
                went(in.op == Op::Calli ? Way::Call : Way::Jump, pc, next);
            }
            return;
        case Course::Return:
            ran(pc);
            if (call_before(core, next) == Op::Illegal) {
                went(Way::Return, pc, next);
            }
            return;
    }
}

}  // namespace sim::c166
