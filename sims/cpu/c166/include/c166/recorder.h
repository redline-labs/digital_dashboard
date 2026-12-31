// Records what the program does (common/profile.h) while a machine has it: Machine::record(). The machine then runs its
// instructions one at a time, whatever its engine, with the same results; the JIT's code has nowhere to look from.
//
// Not recorded: the system stack, what the compiler's own stack holds (through R0, below), and instruction
// fetches.
#pragma once

#include <cstdint>

#include "c166/core.h"
#include "c166/isa.h"
#include "common/recorder.h"

namespace sim::c166 {

class Recorder : public common::Recorder {
   public:
    Recorder() : common::Recorder(kFlashBase, kCodeWords, 1) {}

    // `in`, at `pc`, ran, and `next` is what comes after it.
    void executed(const Core& core, uint32_t pc, const Insn& in, uint32_t next);
    // `in`, at `pc`, accesses `size` bytes.
    void accessed(uint32_t pc, const Insn& in, uint32_t address, uint8_t size, bool write) {
        // Keil keeps variables on a stack that R0 points to. Its addresses mean something else at every call.
        const Operand& o = write ? in.a : in.b;
        if (o.r != 0 || !indirect(o.mode)) {
            used(pc, address, size, write);
        }
    }

   private:
    static constexpr bool indirect(Mode mode) {
        return mode == Mode::Ind || mode == Mode::IndInc || mode == Mode::IndDec || mode == Mode::IndOff;
    }
};

}  // namespace sim::c166
