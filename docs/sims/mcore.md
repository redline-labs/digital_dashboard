---
title: mcore
parent: Simulators
nav_order: 5.6
---

# mcore

## Overview

The Motorola/Freescale M·CORE M340 as the SC560002 carries it: a big-endian
32-bit core with 16-bit instructions, two register files, a vector table of its
own and a memory protection unit in its address space. With it come the machine
that runs it, a cost model that gives each instruction its cycles, a
disassembler, and an assembler for programs written in C++, so the tests need no
target toolchain.

Three engines run the same core under one contract: an interpreter, a block
engine that runs from a decode cache, and a JIT that translates to the host's
code through asmjit, on x86-64 and AArch64. On any other host the JIT engine
runs the block engine and says so.

It is a CPU, not a microcontroller. The interrupt controller, the timers and the
flash controller belong to the SoC that maps them; the wiring they share is
[common](common.html). The protection unit and the cache's registers are the
core's, and are here.

The core's reference manual was not at hand. What the manuals of its relatives
leave open was measured on a unit, and [mcore hardware notes](mcore-core.html)
has all of that with its sources. What instructions cost, and the cache, are in
[mcore timing](mcore-timing.html).

## Public headers

| Header | |
| --- | --- |
| `mcore/isa.h` | `Op`, `Insn` (8 bytes), the control registers, the mnemonic and the disassembler. |
| `mcore/decode.h` | `decode`: an instruction from its word. |
| `mcore/semantics.h` | What instructions do, written once over a swappable *domain*. |
| `mcore/interp.h` | The domain in which a value is a number: the interpreter. |
| `mcore/lift.h` | The domain in which a value is a P-code varnode, for the decompiler. |
| `mcore/language.h`, `mcore/program.h` | (`mcore_decompile`) Registers and GCC's calling convention as constexpr tables, a program for [sim study](study.html), and the handlers that its vector table names. |
| `mcore/assembler.h` | `encode::`: one function for each instruction, which gives its word. |
| `mcore/cpu.h`, `mcore/cpu_state.h` | Executing one instruction or a run of them, and what that needs of its environment; the registers, the PSR's bits and the vectors. |
| `mcore/block_engine.h` | `Block`, `BlockCache`, `run_blocks`. |
| `mcore/jit.h` | `JitEngine`, its `Stats`, and `kHostHasJit`. |
| `mcore/machine.h` | `Machine` and `MachineConfig`: composition, time, the run loop, exceptions, watches, hooks, records and snapshots. |
| `mcore/memory_map.h` | `MemoryMap`: RAM, ROM and device windows, and the `FlashWritePort` of a flash controller. |
| `mcore/device.h` | `Device`, what one can tell the machine beyond `common::MmioDevice`; `Placement`, `DeviceRegister`, `RegisterBytes`. |
| `mcore/interrupts.h` | `InterruptController`: the one request the core sees. |
| `mcore/mpu.h` | `Mpu`: the protection unit. |
| `mcore/cache.h` | `CacheController`, the cache's registers, and `CoreSpaceTail`, the core's space above them. |
| `mcore/bad_access.h` | `BadAccessLog`: accesses the hardware has no proper answer for, and what came of each. |
| `mcore/cost.h`, `mcore/code_scan.h` | `CostModel`, and what it asks about the code around an instruction ([timing](mcore-timing.html)). |
| `mcore/recorder.h` | `Recorder`: what a program does, for `sim study`. |
| `mcore/target.h` | (`mcore_debug`) The core's half of a debugger target, and `firmware_hash`. |

## Using it

Link the CMake target `mcore`. Map the memories, give the machine its code, add
the devices, and reset:

```cpp
Machine m(MachineConfig{.engine = common::Engine::Jit});
m.mem.add_rom(0, flash, "flash");
m.mem.add_ram(0x400000, 0xC000, "ram");
m.set_code(flash);
m.add(std::make_shared<Mpu>(), {Mpu::kBase, Mpu::kSize});
m.add(intc, {intc_base, intc_size});
m.set_interrupt_controller(intc.get());
m.reset(0);  // starts at the address in word 0 of the vector table at 0
m.run_until(m.now() + ticks);
```

`MachineConfig::engine` is the block engine unless it is set. Time is in ticks
of `tick_hz`, 240 MHz, a multiple of the 12, 24, 40 and 80 MHz that the part
runs at from an 8 MHz crystal. The core starts at `core_hz`, 80 MHz, until
something calls `set_core_clock()`; a rate that is no whole number of ticks is
rounded and logged.

Instructions, and the literals of `lrw`, `jmpi` and `jsri`, come from the *code
view*, a copy of the flash from address 0 that `set_code()` takes. Data accesses
go through the memory map. `patch_code()` changes the view only, for a test that
wants another instruction there; `store_flash()` changes the flash and the view,
for a flash controller. `code_size`, 4 MB, bounds the view, and with it the
addresses that can have a pc watch. Code in RAM runs from the RAM.

A device of a peripheral that other cores have too is a plain
`common::MmioDevice`. One derived from `mcore::Device` can also say which
registers a user may not touch, until when a register reads the same, and whether
a write can move another device's event, and hears of a change of the core's
clock. `Placement` has the window, the parts of it that answer (all, unless it
names some), and the registers for supervisors only. Where two regions overlap,
the one added last wins.

## Behaviour worth knowing

### The engines

The engines must agree instruction by instruction: registers, memory, device
accesses, exceptions, the cost model's state and the cycle count. What an
instruction does is in `semantics.h` alone, the JIT's included, so agreement
proves nothing about it: that is for `mcore_test_core`, whose expected values
come from the manuals and the measurements.

The block engine keeps blocks of up to 32 decoded instructions. A block stays
within a page of 1 KB, ends at a jump, call, return, exception or write of a
control register, and goes on past a conditional branch that is not taken.
Blocks are dropped when their code changes. A store onto decoded code in RAM
drops the 4 KB around it, a change of the protection unit's state drops what was
decoded under the old one, and a change of the cache's mode drops every block.

The JIT translates a block that has run `jit_threshold` times, 16 unless it is
set. It asks `semantics.h` for the effect of each instruction and looks for the
native operations with that effect; an instruction that has none becomes a call
of the interpreter's. Blocks go on in one another directly, by a link where the
target is known and through a table where a register has it. Loads and stores of
the largest RAM and loads of the flash at 0 are native while no listener wants to
hear of them. `Machine::jit()->stats()` tells what was translated, and is there
once the JIT has run.

Native code does not look at the limit, so a block is entered only if all of its
instructions are certain to start before it; the block engine runs the others.
It also runs blocks at a watched pc, loops that poll a device, blocks whose code
is not cached while the cache is on, and everything while `on_instruction` or a
recorder is set. When the code memory (`jit_code_bytes`, 64 MB, reserved and not
taken) is full, all translations are dropped and made again as the code runs.

{: .warning }
The AArch64 JIT has never run on an AArch64 host. Its code was run in a small
interpreter for it on an x86-64 host, where 116,000 random cases agreed with the
block engine (January 2027). Flushing the instruction cache, macOS, and the
`preserve_most` calls that clang compiles there are untested.

### Time

The clock is the sum of what the instructions cost. The run loop runs the core
in *quanta*, each up to the next event of a device and at most 2^20 cycles long,
and between them syncs the devices that are due and looks at the interrupts. An
access that moves an event earlier or changes the requested interrupt ends the
quantum after its instruction; an `ldm`, `stm`, `ldq` or `stq` moves all its
words first. Most of those looks find nothing to do and are made without leaving
the engine.

A quantum outlives the `run_until()` that planned it, so a run cut into calls
anywhere is the run in one piece. Only what comes from outside between two calls,
an interrupt line or an earlier event, makes the machine plan again.

Devices are synced in the order they were added, those that bring input first,
until none is due. One that stays due with the same event after its sync is a
mistake in its model: it is logged once and planned past.

A change of the core's clock syncs every device to that moment, tells those
derived from `mcore::Device`, and ends the quantum. `cycle_scale_percent` above
100 makes a slower core than the cost model's, to see what depends on the margin.
`idle_cycles()` counts the cycles in which the core did not run.

### How a run ends

| `run_until()` returns | |
| --- | --- |
| `Limit` | The time is reached. |
| `Watch` | A watched pc, before its instruction. |
| `Break` | `request_break()` from a device or hook, before the next instruction. A data watch ends a run so, after the instruction that made the access. |
| `Exit` | `request_exit()`, which any thread may call. Every later run ends at once too, until `clear_exit()`. |
| `Illegal` | A stop that the machine has no exception for. |

{: .note }
An exit is looked at between quanta. Where no device has an event, up to 2^20
cycles can run before it.

### Exceptions and interrupts

Every exception goes through the vector table at VBR;
[mcore hardware notes](mcore-core.html#exceptions) has the vectors, and what
each does to the PSR. The core sees one request from its
`InterruptController`: a vector, and whether it is a fast one. It is taken
between instructions, and wakes a core that sleeps.

A store to the interrupt controller takes time to reach the core, and an
instruction that enables interrupts lets one more run before a request that was
held, or two where cached code runs ahead of its stores. The machine keeps the
count; a controller asks `Machine::controller_delay()` how long after a store
its request counts. The
[figures](mcore-core.html#when-a-request-reaches-the-core) are measured ones.

### When the core does not run

Time passes, and devices go on, in each of these states.

| | |
| --- | --- |
| `sleeping()` | After `wait`, `doze` or `stop`, until an interrupt that is enabled. It returns to the instruction after. |
| `spinning()` | In a `br` to itself, a program's dead end or an idle loop. An interrupt is taken and returns to the branch. `first_spin()` has when and where the first was, and no reset clears it. |
| `bus_hung()` | In a fetch that the bus never ends. Only a reset helps. |
| `powered` false | After `hold_reset()`, which also resets the devices. To start it again, set `powered` and call `reset()`: that alone does not set it. |

A chip that resets itself calls `request_reset(cause)`. The machine calls
`on_reset_request` before the next instruction, and that does the reset. Time
goes on through a reset.

### Loops that poll a device

The block engine does not run every pass of a loop that waits for a register. It
knows one by its shape, a load, at most six instructions that change only
registers, and a `bt` or `bf` back to the load, and by what a pass did: one
device access, and registers, C and cost history as before it. The passes from
there to the time that `Device::read_stable_until()` gives are taken at once.
They cost the same cycles and count as device accesses, and `on_read`,
`on_device_access` and a snoop hear each at its own time. `skipped_passes()`
counts them.

A device that does not say how long its register is stable has every pass run.
So do all devices while `on_instruction`, a recorder or an injected transfer
error is set. The interpreter runs every pass always, and the JIT leaves such
loops to the block engine.

### Bad accesses

An access that the hardware has no proper answer for is counted in
`mem`'s `BadAccessLog` with what came of it, and logged once for its instruction,
kind and direction. The log keeps the first 100, and at most 64 addresses of an
instruction, so a scan of memory does not hide the others.
[mcore hardware notes](mcore-core.html#bad-accesses) has the kinds and the
reactions. A device says that an access went beyond its registers through
`bus_note`. A host's `peek` and a write to a read-only register are not reported.

`add_bus_error()` makes transfer errors on purpose, by address, kind, time and
number, to see what a program does about them.

### Watches, hooks and records

`watch_pc()` and `add_data_watch()` end a run; `on_pc()` and `on_data()` call a
function instead, which may drive a device or ask for a break. A pc outside the
code window throws `std::out_of_range`, so there is no watch on code in RAM above
`code_size`. A run that goes on from a stop does not call the pc's hook again.

The machine's other listeners (`on_read`, `on_write`, `on_instruction`,
`on_device_access`, `on_exception`, `on_return`, `on_psr_change`, `on_quantum`,
`on_core_clock`) are public functions, each empty by default. `on_read`,
`on_write` and `on_instruction` keep the JIT from accessing memory itself.
`set_read_hook()` can change what the program reads in chosen 1 KB pages, and
`set_snoop()` sees data reads as the core gets them, as a signature register on
the bus does. None of them changes a run that does not act on what it hears.

`records()` counts exceptions by vector, traces, device accesses, illegal
instructions and privilege violations by pc, and keeps the first 100 access
faults. A reset does not clear it.

`peek()` reads as the program would and changes nothing, in a device either: the
machine puts back the state of what it read. `poke()` writes RAM and devices and
returns false for flash and for addresses where nothing is.

### Snapshots

A snapshot has the core, the cost model's state with the cache, the RAM and the
devices, the clock and the quantum in progress, the records and the bad
accesses. It has neither the flash nor the code view, which a board that
programs its flash has to keep itself. Restoring one into a machine with other
memories or devices throws.

### Debugging and recording

`mcore::Target` is the core's half of the shared debugger
([common](common.html)); a board derives from it and adds its `reset()` and
names. It has r0 to r15, `pc`, `psr`, `vbr`, the saved pairs, `ss0` to `ss4`,
`sp` and `cycles`, and by name also `other_r0` to `other_r15`, the register file
that is not in use. The core keeps no chain of frames: return addresses are r15
and the words among the first 256 of the stack that point behind a call, at most
16. One that an earlier call left there counts too.

The recorder keeps, for [sim study](study.html), which instructions ran, which
way branches went, where indirect jumps, calls and returns went, and what each
instruction accessed. It leaves out the stack (accesses based on r0, `ldm` and
`stm`), literals, fetches, and addresses above 24 bits. A recorded run ends as
one that is not recorded does. A profile goes by the SHA-256 of the flash at 0.

For the decompiler, `language.h` has GCC's convention: arguments in r2 to r7 and
then on the stack from 0(r0), a `long long` in an even pair with the high word
first, the result in r2 or r2:r3, and r0 and r8 to r14 preserved.

## Tests

| Target | Proves |
| --- | --- |
| `mcore_test_core` | Each instruction against the manuals and the measurements, edge values included. A case lists what changes, and everything else must not. |
| `mcore_test_semantics` | The P-code of every instruction word, run on random registers and memory, against the interpreter. |
| `mcore_test_decompile` | C from functions as GCC writes them: arguments in registers and on the stack, `long long` pairs, a switch table, structures, calls through pointers, a chip's register names, and handlers found from the vector table. |
| `mcore_test_exceptions` | Each exception, its vector, EPC and PSR: alignment, divides, illegal and accelerator words, odd addresses, privilege, traps, the unrecoverable error, the trace modes, VBR, the alternate registers, returns, and the low-power instructions. |
| `mcore_test_machine` | The clock and events, skipped polling loops, interrupts at the same cycle on each engine however the run is cut, `idly4`, byte order, bad accesses, the protection unit, changed code, snapshots, watches, hooks, `peek` and the recorder. |
| `mcore_test_cost`, `mcore_test_cache` | What instructions cost, uncached and cached ([timing](mcore-timing.html#tests)). |
| `mcore_test_block_engine` | Code that changes after an engine has kept it, runs that end inside a block, and hooks set after code has run. |
| `mcore_test_jit` | The translator: what a helper is given, code memory that is full, code that cannot be written, and the cost history that native code holds back. |
| `mcore_test_jit_lockstep` | The three engines step by step on what only the JIT does: links between blocks, a flush among them, a store into the block that is running, and a limit, a break or an interrupt at every cycle of chained code. |
| `mcore_test_target` | What the debugger needs of this core, on every engine, and a recorded profile. |
| `mcore_test_engine_diff_block`, `mcore_test_engine_diff_jit` | Random programs give identical state on the interpreter and on the other engine after every slice (slow): with interrupts, protection, the cache, changes of the clock, transfer errors, hooks, patches, snapshots and resets. The JIT's is skipped on a host without one. |
| `mcore_test_engine_diff_recorded` | The same with a recorder on the block engine, which must change nothing (slow). |
| `mcore_test_engine_diff_catches_broken` | The same check against a run corrupted on purpose must find a difference (slow). |

`mcore_engine_diff --engine block|jit|recorded|broken --cases N --seed S` runs
more of them, and prints both machines' state at the first difference.

The core was ported from a simulator whose semantics were held to a unit word by
word ([mcore hardware notes](mcore-core.html#how-it-was-checked)). The port with
its x86-64 JIT agreed with that one's engines on random programs, but for one
artefact of the original, which ran an empty quantum when a run ended exactly at
an interrupt's entry. The port itself has not been compared with a unit.
