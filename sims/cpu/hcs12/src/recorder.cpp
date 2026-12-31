#include "hcs12/recorder.h"

namespace sim::hcs12 {

namespace {

// What an instruction can do to the program's course that is worth a note.
enum class Course : uint8_t { On, Conditional, Call, Jump, Return };

// Where the operand says to go is in a register or in memory.
bool is_computed(const Operand& o) {
    switch (o.mode) {
        case Mode::Direct: case Mode::Extended: return false;
        case Mode::Offset: return o.base != Reg::Pc;
        case Mode::None: case Mode::Register: case Mode::Imm8: case Mode::Imm16: case Mode::PreStep: case Mode::PostStep:
        case Mode::AddA: case Mode::AddB: case Mode::AddD: case Mode::Indirect: case Mode::IndirectD:
            break;
    }
    return true;
}

Course course_of(const Insn& in) {
    switch (in.op) {
        case Op::Jsr: case Op::Call: return is_computed(in.src) ? Course::Call : Course::On;
        case Op::Jmp: return is_computed(in.src) ? Course::Jump : Course::On;
        case Op::Rts: return Course::Return;
        case Op::Bhi: case Op::Bls: case Op::Bcc: case Op::Bcs: case Op::Bne: case Op::Beq: case Op::Bvc: case Op::Bvs:
        case Op::Bpl: case Op::Bmi: case Op::Bge: case Op::Blt: case Op::Bgt: case Op::Ble: case Op::Dbeq: case Op::Dbne:
        case Op::Tbeq: case Op::Tbne: case Op::Ibeq: case Op::Ibne: case Op::Brset: case Op::Brclr:
            return Course::Conditional;
        // Where these go is in the code, or, for RTI, wherever the interrupt came
        case Op::Bra: case Op::Brn: case Op::Bsr: case Op::Rtc: case Op::Rti: case Op::Swi: case Op::Trap: case Op::Wai:
        case Op::Stop: case Op::Bgnd: case Op::Nop: case Op::Ld:
        case Op::St: case Op::Add: case Op::Adc: case Op::Sub: case Op::Sbc: case Op::Cmp: case Op::And: case Op::Bit:
        case Op::Eor: case Op::Or: case Op::Maxr: case Op::Minr: case Op::Maxm: case Op::Minm: case Op::Lea:
        case Op::Psh: case Op::Pul: case Op::Tfr: case Op::Exg: case Op::Inr: case Op::Der: case Op::Neg: case Op::Com:
        case Op::Inc: case Op::Dec: case Op::Lsr: case Op::Rol: case Op::Ror: case Op::Asr: case Op::Asl: case Op::Clr:
        case Op::Tst: case Op::Bset: case Op::Bclr: case Op::Lsrd: case Op::Asld: case Op::Mov: case Op::Mul:
        case Op::Emul: case Op::Emuls: case Op::Idiv: case Op::Idivs: case Op::Fdiv: case Op::Ediv: case Op::Edivs:
        case Op::Emacs: case Op::Daa: case Op::Tbl: case Op::Etbl: case Op::Andcc: case Op::Orcc: case Op::Mem:
        case Op::Rev: case Op::Revw: case Op::Wav: case Op::Wavr:
            return Course::On;
    }
    return Course::On;
}

}  // namespace

void Recorder::executed(uint16_t pc, const Insn& in, uint16_t next, bool after_call) {
    using Way = common::Profile::Way;
    const Course course = course_of(in);
    if (course == Course::Conditional) {
        ran(pc, next != in.next);
        return;
    }
    ran(pc);
    switch (course) {
        case Course::Call: went(Way::Call, pc, next); return;
        case Course::Jump: case Course::Return:
            // (a routine that takes its arguments off the stack has pulled the return address, and returns by a JMP)
            if (!after_call) {
                went(course == Course::Jump ? Way::Jump : Way::Return, pc, next);
            }
            return;
        case Course::On: case Course::Conditional: return;
    }
}

}  // namespace sim::hcs12
