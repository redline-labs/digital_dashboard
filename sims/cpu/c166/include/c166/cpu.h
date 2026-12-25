// The C166S V2 core: running one instruction, and the run loop the interpreting engines share.
//
// An access sees s.cycles as it will be at the instruction's end.
#pragma once

#include "c166/core.h"
#include "c166/isa.h"

namespace sim::c166 {

class Machine;
class Recorder;

// Runs one instruction, already decoded, with pc at it.
Stop execute(Core& c, Machine& m, const Insn& in);

// Until the limit or a stop. The interpreter decodes as it goes; the block engine keeps what it decoded.
Stop interpret(Core& c, Machine& m);
Stop run_blocks(Core& c, Machine& m);
// As the block engine, telling `recorder` of everything.
Stop run_recorded(Core& c, Machine& m, Recorder& recorder);

// What comes before an instruction: the trap or request that is due, if the core may take it now. True if it did.
bool take_pending(Core& c, Machine& m);

// The instruction at `pc`, wherever that is. False if there is no code there.
bool fetch(const Core& c, uint32_t pc, Insn& out);

// What called to come back to `ret`, going by what is in front of it: Calls, from another segment perhaps; Calla for any
// call within one; Illegal if nothing there is a call.
Op call_before(const Core& c, uint32_t ret);

}  // namespace sim::c166
