// Advanced SIMD data processing (ARMv7-A A7.4): every NeonOp but the loads and stores, which need the memory
// environment and live in cpu.h. Integer saturation sets FPSCR.QC; floating point runs with the standard FPSCR value
// (fp::neon_env) and accumulates its flags in the real FPSCR.
#pragma once

#include <cstdint>

#include "armv7/cpu_state.h"
#include "armv7/isa.h"

namespace sim::armv7::neon {

// Executes `in` (one of the NeonThreeSame .. NeonDup families). False: the encoding is UNDEFINED after all.
bool execute(CpuState& s, const Insn& in);

// VDUP (ARM core register): `value`'s low element replicated into every lane of D/Q `in.rn`.
void dup_core(CpuState& s, const Insn& in, uint32_t value);

}  // namespace sim::armv7::neon
