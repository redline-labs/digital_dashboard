// One-line disassembly of a CPU12 instruction, for traces, the debugger and the agent ("ldaa 2,x+").
#pragma once

#include <string>

#include "hcs12/isa.h"

namespace sim::hcs12 {

std::string mnemonic(const Insn& in);
std::string disassemble(const Insn& in);

}  // namespace sim::hcs12
