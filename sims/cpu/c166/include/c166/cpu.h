// The C166S V2 core: the semantics of every instruction, and the run loop the interpreting engines share.
//
// An access sees s.cycles as it will be at the instruction's end.
#pragma once

#include "c166/core.h"
#include "c166/isa.h"

namespace sim::c166 {

class Machine;

// Runs one instruction, already decoded, with pc at it.
Stop execute(Core& c, Machine& m, const Insn& in);

// Until the limit or a stop. The interpreter decodes as it goes; the block engine keeps what it decoded.
Stop interpret(Core& c, Machine& m);
Stop run_blocks(Core& c, Machine& m);

// What comes before an instruction: the trap or request that is due, if the core may take it now. True if it did.
bool take_pending(Core& c, Machine& m);

// The instruction at `pc`, wherever that is. False if there is no code there.
bool fetch(const Core& c, uint32_t pc, Insn& out);

// Whether the condition (a JMPR code or an extended one) holds.
constexpr bool condition(uint8_t code, uint16_t flags) {
    const bool n = (flags & psw::kN) != 0, carry = (flags & psw::kC) != 0, v = (flags & psw::kV) != 0;
    const bool z = (flags & psw::kZ) != 0, e = (flags & psw::kE) != 0;
    switch (code) {
        case cc::kUc: return true;
        case cc::kNet: return !z && !e;
        case cc::kZ: return z;
        case cc::kNz: return !z;
        case cc::kV: return v;
        case cc::kNv: return !v;
        case cc::kN: return n;
        case cc::kNn: return !n;
        case cc::kC: return carry;
        case cc::kNc: return !carry;
        case cc::kSgt: return !z && n == v;
        case cc::kSle: return z || n != v;
        case cc::kSlt: return n != v;
        case cc::kSge: return n == v;
        case cc::kUgt: return !z && !carry;
        case cc::kUle: return z || carry;
        case cc::kNusr0: return (flags & psw::kUsr0) == 0;
        case cc::kNusr1: return (flags & psw::kUsr1) == 0;
        case cc::kUsr0: return (flags & psw::kUsr0) != 0;
        case cc::kUsr1: return (flags & psw::kUsr1) != 0;
        default: return false;
    }
}

}  // namespace sim::c166
