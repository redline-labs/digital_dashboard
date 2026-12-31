// The CPU engines and their contract: every engine takes (CpuState&, Env&), runs to the environment's cycle limit or a
// stop, and must give identical steps, stops and bus accesses:
//
//   Interpreter  decodes each instruction as it runs it (hcs12/cpu.h interpret)
//   Block        decodes code in flash once (hcs12/block_engine.h)
//   Jit          runs code in flash as x86-64 code, translated the first time it is reached (hcs12/jit/jit_engine.h);
//                while a pc or data watch is set, or on another host, the machine runs the Block engine
//
// Code in RAM (a flash driver runs there) is interpreted by all three, so a write to RAM never has to look for it.
//
// hcs12_engine_diff runs random programs on two engines and compares them after every slice.
#pragma once

#include "common/engine.h"

namespace sim::hcs12 {

using CpuEngine = common::Engine;
using common::engine_name;
using common::parse_engine;

#if defined(__x86_64__)
inline constexpr CpuEngine kDefaultCpuEngine = CpuEngine::Jit;
#else
inline constexpr CpuEngine kDefaultCpuEngine = CpuEngine::Block;
#endif

}  // namespace sim::hcs12
