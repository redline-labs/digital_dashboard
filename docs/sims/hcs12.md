---
title: hcs12
parent: Simulators
nav_order: 6
---

# hcs12

## Overview

A Freescale HCS12 (CPU12) core: the instruction set with its cycle counts, the
fuzzy logic instructions included; the machine that runs it with devices,
interrupts and time; and a disassembler. Three engines run the same core under
one contract: an interpreter, a block engine, and a JIT that translates to x86-64
through asmjit. A host without a JIT backend runs the block engine.

It is a CPU, not a microcontroller: the modules of a particular part are the
SoC's ([mc9s12p](mc9s12p.html)), and the wiring they share is
[common](common.html). It is not an [hc08](hc08.html): the two have a mnemonic
style in common and no encoding.

## Public headers

| Header | |
| --- | --- |
| `hcs12/isa.h`, `hcs12/disasm.h` | `Insn`, `Op` and `decode()`, `constexpr`; the disassembler. |
| `hcs12/semantics.h` | What instructions do, written once over a swappable *domain*. |
| `hcs12/interp.h` | The domain in which a value is a number: the interpreter, and `static_assert`s. |
| `hcs12/lift.h`, `hcs12/fuse.h` | The domain in which a value is a P-code varnode: an instruction for the decompiler, and two that are one 16-bit operation. |
| `hcs12/language.h`, `hcs12/program.h` | (`hcs12_decompile`) Registers and CodeWarrior's calling convention as constexpr tables, and a program for [sim study](study.html). |
| `hcs12/routines.h` | (`hcs12_decompile`) The routines of CodeWarrior's library that a prototype cannot describe. |
| `hcs12/cpu.h` | Executing one instruction, and the run loop every engine shares. |
| `hcs12/block_engine.h`, `hcs12/jit/jit_engine.h` | The other two engines. |
| `hcs12/engines.h` | `CpuEngine`, `parse_engine`, and the contract every engine keeps. |
| `hcs12/machine.h`, `hcs12/periph.h` | `Machine` and `Periph`: devices, interrupts, time, watches, snapshots. |
| `hcs12/recorder.h` | `Recorder`: what ran, which way it went and what memory it used, for [sim study](study.html). A machine that has one runs the block engine's loop, with the same results. |
| `hcs12/target.h` | (`hcs12_debug`) The core as the shared debugger sees it. |

## Using it

Link the CMake target `hcs12`. Add devices, load the flash, and call
`Machine::run_until`. A device whose next event moves without an access to it must
call `Machine::reschedule`.

## Behaviour worth knowing

The engines stop on the same instruction with the same registers, memory and
cycle count, wherever a run is cut. Code in RAM is interpreted by all three.

`semantics.h` describes an instruction once, so the engines agreeing does not show
that it is right. The vectors in `tests/test_semantics.cpp` are from the CPU12
manual. `RTI` is in the JIT a second time, because interrupts are most of what a
controller's firmware does.

An address the JIT cannot know to be memory is looked at before it is used. What a
block reaches from X, Y and SP by constants is looked at once, at its start. A
register at a constant address is read and written straight from the JIT's code,
and the block is left behind it if an interrupt or an event is due. Where any of
this does not hold, and near the end of a run, a second copy of the block takes
over, which can be entered at every instruction and checks before each one.

A pc or data watch, or a recorder, makes the machine run without the JIT while it
is set.

## The decompiler's half

CodeWarrior pushes a function's arguments in order and keeps the last one in B, D
or X:D. The first argument of a prototype is therefore the one furthest up the
stack, and the C shows the arguments of a function without a prototype in that
order too.

The compiler's library compares and shifts longs in routines that leave the result
in the flags or take it in X:Y, and one reads a `switch`'s table from behind the
call. `hcs12/routines.h` recognises them by running them on the interpreter with
many operands, not by their bytes, and hands over a call of one as the operation
it does. The C then has `a < b`, `n << 3` and `switch`. The library's `float`
routines are functions like any other: give them a prototype.

The compiler also moves code that several functions share into a routine that
works on its caller's stack frame. The decompiler does not see through that: in
such a function `in_stack_` variables appear, or a loop seems endless because its
counter is changed in the routine.

A function that ends in `RTC` is a far one, and its C says `__far`. Its caller's
page is on the stack below its arguments. A prototype need not say so: the
decompiler goes by the code.

Addresses are 16 bits, so a banked program can be studied only as far as the one
page that the image shows. These calls have no P-code, and the decompiler warns
and stops there instead of guessing:

- a `CALL` to a page that the image does not have;
- a `CALL` whose address or page is computed or in memory;
- a call that does not match its function: `CALL` to one that ends in `RTS`, or
  `JSR` to one that ends in `RTC`.

No firmware that uses `CALL` has been studied: this has been tried only on code
written for the tests. The fuzzy logic instructions have no P-code either.

Differences from the part: the fuzzy logic instructions cannot be interrupted, and
run to their end; `STOP` leaves the clocks running, as `WAI` does; `BGND` does
nothing, as no debugger is attached; an `RTI` straight into another interrupt
takes the cycles of both.

## Tests

| Target | Proves |
| --- | --- |
| `hcs12_test_core` | Encodings, lengths and cycles; the semantics against the manual; the run loop's contract, code that changes and the JIT's past mistakes, on every engine; the machine; what a recorder is told. |
| `hcs12_test_lift` | Every encoding as P-code against the interpreter, and pairs of instructions as one. |
| `hcs12_test_decompile` | The decompiler over this core and CodeWarrior's convention, the library's routines and code that only looks like them, `switch` tables, and images that stop short. |
| `hcs12_test_target` | What the debugger needs of this core: registers by name, memory, breakpoints, watches, stepping, snapshots and profiles, on every engine. |
| `hcs12_test_engine_diff_block`, `hcs12_test_engine_diff_jit`, `hcs12_test_engine_diff_recorded` | Random programs with interrupts, devices and moving deadlines give identical state on the interpreter and on the other engine (slow). |
| `hcs12_test_engine_diff_catches_broken` | The same check against an engine broken on purpose must find a difference: a checker that cannot fail proves nothing. |
