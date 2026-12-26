---
title: avr
parent: Simulators
nav_order: 5
---

# avr

## Overview

An 8-bit AVR core (AVRe+, the megaAVR parts up to 32 KB of flash): the
instruction set with its cycle counts, the machine that runs it with devices and
interrupts, a disassembler, and a small assembler for the tests. Three engines
run the same core under one contract: an interpreter, a block engine, and a JIT
that translates to x86-64 through asmjit. A host without a JIT backend runs the
block engine.

It is a CPU, not a microcontroller: the modules of a particular part are the
SoC's ([atmega32c1](atmega32c1.html)), and the wiring they share is
[common](common.html).

## Public headers

| Header | |
| --- | --- |
| `avr/isa.h` | `decode`, `Insn` and `Op`, cycle counts, the disassembler. |
| `avr/core.h` | The state the engines and generated code share: registers, I/O and SRAM as one array, and how each I/O address is accessed. |
| `avr/cpu.h` | Executing one instruction. |
| `avr/engines.h` | `Engine`, `parse_engine`, and the contract every engine keeps. |
| `avr/machine.h` | `Machine` and `Device`: devices, interrupts, time, watches, snapshots. |
| `avr/jit.h` | The JIT: traces, tiers, its counters. |
| `avr/assembler.h` | `Assembler`: any instruction, with labels. |

## Using it

Link the CMake target `avr`. Add devices, load the flash, and call
`Machine::run_until`. Time is the CPU clock and there is no other one.

A device says for each register how it is accessed. `Plain` is a byte in memory
the device keeps current, `Device` is a call, and `Gated` is a call only when
the write changes a bit that matters now. Port registers have `quiet_bits` too,
for SBI and CBI on pins nothing listens to. All three engines go by the same
tables, so what the JIT does inline is the device's decision.

## Behaviour worth knowing

The engines stop on the same instruction with the same registers, memory, SREG
and cycle count, wherever a run is cut. Nothing is skipped to go faster: an idle
loop runs every iteration.

The JIT translates the path a program usually takes, through jumps, calls and
returns, into one trace. A guest register lives in a host register inside a
trace, and an SREG flag is computed only where something reads it. A trace is
entered only if all of it fits before the next event, so there are two lengths:
up to 64 instructions, and up to 8 for the stretch in front of an event.

A pc or data watch makes the machine run without the JIT while it is set.

SPM does not write the flash; the SoC logs it.

## Tests

| Target | Proves |
| --- | --- |
| `avr_test_core` | Decoding of every word, the disassembler, instructions and flags, interrupts and their latency, events, sleep, watches and snapshots, on every engine. |
| `avr_test_engine_diff_block`, `avr_test_engine_diff_jit` | Random programs with interrupts, port writes and moving deadlines give identical state and device accesses on the interpreter and on the other engine (slow). |
| `avr_test_target` | What the debugger needs of this core: registers by name, memory, breakpoints, watches, stepping and snapshots, on every engine. |
| `avr_test_engine_diff_catches_broken` | The same check against an engine broken on purpose must find a difference: a checker that cannot fail proves nothing. |
