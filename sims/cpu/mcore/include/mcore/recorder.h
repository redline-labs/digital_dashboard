// Records what the program does (common/profile.h) while a machine has it: Machine::record(). The machine then runs no
// code of the JIT, with the same results.
//
// Not recorded: what is on the stack, whose addresses mean something else at every call, the core's own space, whose
// addresses have more than 24 bits, literals, and instruction fetches.
#pragma once

#include <cstddef>
#include <cstdint>

#include "common/recorder.h"
#include "mcore/isa.h"

namespace sim::mcore {

class Recorder : public common::Recorder {
   public:
    // `code_size`: of the addresses from 0 that most of the program is at.
    explicit Recorder(uint32_t code_size = 0x10'0000) : common::Recorder(0, code_size / kInstructionSize, 1) {
    }

    // (the counters, beside what the machine calls)
    using common::Recorder::accesses;
    using common::Recorder::branches;

    void executes(uint32_t pc, const Insn& insn) {
        if (insn.op != Op::Bt && insn.op != Op::Bf) {  // (see branches())
            ran(pc);
        }
    }
    void branches(uint32_t pc, bool taken) {
        ran(pc, taken);
    }
    // `before`: what the word before `to` is.
    void jumps(uint32_t pc, const Insn& insn, uint32_t to, Op before) {
        using Way = common::Profile::Way;
        if (insn.op == Op::Jsr) {
            went(Way::Call, pc, to);
        } else if (insn.op == Op::Dispatch || (insn.op == Op::Jmp && insn.x != kLinkRegister)) {
            went(Way::Jump, pc, to);
        } else if (insn.op == Op::Jmp && before != Op::Jsr && before != Op::Jsri && before != Op::Bsr) {
            went(Way::Return, pc, to);
        }
    }
    void accesses(uint32_t pc, const Insn& insn, uint32_t address, uint8_t size, bool write) {
        const bool literal = insn.op == Op::Lrw || insn.op == Op::Jmpi || insn.op == Op::Jsri;
        const bool on_stack = insn.op == Op::Ldm || insn.op == Op::Stm || insn.y == kStackPointer;
        if (!literal && !on_stack && address <= 0xFF'FFFF) {
            used(pc, address, size, write);
        }
    }

   private:
    static constexpr unsigned kLinkRegister = 15;
};

}  // namespace sim::mcore
