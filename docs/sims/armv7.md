---
title: armv7
parent: Simulators
nav_order: 5.5
---

# armv7

## Overview

The Arm Cortex-A9 as the Zynq-7000 carries it: the ARM and the Thumb-2
instruction sets, the short-descriptor MMU, VFPv3 and Advanced SIMD (NEON).
With it come the machine that runs one to four cores on a 32-bit little-endian
bus, and a disassembler.

Three engines run the same core under one contract: an interpreter, a block
engine that runs from a decode cache, and a JIT that translates to AArch64 or
x86-64 through asmjit. A host without a JIT backend runs the block engine.

It is a CPU, not a microcontroller: the Zynq's interrupt controller, timers and
peripherals belong to the SoC ([zynq7000](zynq7000.html)), and the wiring they
share is [common](common.html).

## Public headers

| Header | |
| --- | --- |
| `armv7/isa.h` | Decoding of both instruction sets, `Insn` and `Op`, the disassembler. |
| `armv7/semantics.h` | What instructions do, written once over a swappable *domain*. |
| `armv7/interp.h` | The domain in which a value is a number: the interpreter, and `static_assert`s. |
| `armv7/lift.h` | The domain in which a value is a P-code varnode, for the decompiler. |
| `armv7/language.h`, `armv7/program.h` | (`armv7_decompile`) Registers and the hard-float procedure call standard as constexpr tables, and a program for [sim study](study.html), with the functions that only pointers lead to. |
| `armv7/neon.h` | Advanced SIMD's arithmetic: each operation's name and operands as a constexpr table, and what it does with the elements. |
| `armv7/fp.h` | VFP arithmetic: rounding, NaNs and the FPSCR's flags. |
| `armv7/cpu.h`, `armv7/cpu_state.h`, `armv7/system.h` | Executing one instruction, the exceptions; the programmer-visible state; the status registers and CP15. |
| `armv7/mmu.h` | The translation table walk. |
| `armv7/machine.h` | `Machine`: the cores in slices, the bus, devices on the schedule, the exclusive monitors, watches, snapshots. |
| `armv7/profile.h` | What ran and where each indirect branch went. |
| `armv7/jit.h` | The JIT and its counters. |

## Using it

Link the CMake target `armv7`. Map memories and devices and call
`Machine::run_until`. The engine is `MachineConfig::engine`; time is the core
clock, one tick per core cycle and one cycle per instruction.

## One description of an instruction

`perform()` in `armv7/semantics.h` says what an instruction does without saying
what a value is. The interpreter, and with it the block engine, runs it on
numbers, the x86-64 JIT on nodes that it then makes host code of, and the lifter
on P-code varnodes. That the engines agree therefore says little about an
instruction being right. The vectors in `armv7_test_semantics` do.

Two things are not in it. The JIT for AArch64 hosts has its own account of the
instructions, and has not been built or run on such a host since this one was
written. What Advanced SIMD does with the elements of a register is in
`neon.cpp`; to the decompiler such an instruction is a function by the
instruction's name, `vmla(q8, q9, q10, 32)`, with the size of an element in bits
last. Loads, stores and moves of whole registers are written out.

## In the C

Whether code is ARM or Thumb is not to be seen in the code itself. It follows
from what leads there, so a function is entered by a pointer, which is odd for
Thumb.

`float` and `double` arguments and results are found in the `s` and `d`
registers. A comparison of floats reads as one. A conversion to an integer that
rounds to the nearest, saturation and the reversals of bits and bytes have no
operator in C and are shown as functions, as are the status registers and CP15.

## Tests

| Target | Proves |
| --- | --- |
| `armv7_test_core` | The instructions of both sets, exceptions, the MMU, VFP and Advanced SIMD, encodings that are not defined, and the disassembler against text from LLVM. |
| `armv7_test_semantics` | The shared semantics against the manual, and the P-code of the instructions, run, against the interpreter. |
| `armv7_test_decompile` | C from functions as compilers write them for the procedure call standard, in both instruction sets. |
| `armv7_test_machine` | The bus, slices, devices, interrupts, exclusives and code that rewrites itself, on every engine. |
| `armv7_test_engine_diff_block`, `armv7_test_engine_diff_jit` | Random programs on two cores give the same state on the interpreter and on the other engine (slow). |
| `armv7_test_engine_diff_catches_broken` | The same check against a run corrupted on purpose must find a difference. |
| `armv7_test_target` | What the debugger needs of this core: registers by name, memory, breakpoints, watches and stepping. |

The interpreter was also compared with Unicorn on random instructions, by hand;
that is not a test here, because it needs Unicorn.
