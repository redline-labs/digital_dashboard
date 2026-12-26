// The engines and their contract: each runs the core to its cycle limit or a stop, with identical state, stops and bus
// accesses at every instruction. They differ in where the instruction comes from:
//
//   Interpreter  decodes each instruction as it runs it (avr/cpu.h)
//   Block        runs instructions decoded once
//   Jit          runs translated host code (avr/jit.h); x86-64 only. While a watch is set, and on other hosts, the
//                machine runs the Block engine instead
//
// tools/engine_diff.cpp runs random programs on two of them and compares.
#pragma once

#include "common/engine.h"

namespace sim::avr {

using common::Engine;
using common::engine_name;
using common::parse_engine;

#if defined(__x86_64__)
inline constexpr bool kHostHasJit = true;
#else
inline constexpr bool kHostHasJit = false;
#endif
inline constexpr Engine kDefaultEngine = kHostHasJit ? Engine::Jit : Engine::Block;

}  // namespace sim::avr
