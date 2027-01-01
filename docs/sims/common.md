---
title: common
parent: Simulators
nav_order: 3
---

# common

## Overview

What every emulator under [sims](index.html) is wired from: simulated
time in ticks, the electrical net between parts, interrupt lines, a CAN bus
between simulated controllers, snapshot I/O, and the record of where a model is
known to be incomplete. It has no CPU and no device in particular;
[hc08](hc08.html), [e200](e200.html) and [gz60](gz60.html) are built on it, and
a simulator assembles a product from those.

Header-only, CMake target `sim_common`. What a debugger needs of a device is
`sim_common_debug`. The JIT's host side is the separate target
`sim_common_jit` (it links asmjit): the W^X code memory, the error the JIT layer throws,
and a probe that assembles and runs a tiny host function.

## Public headers

| Header | |
| --- | --- |
| `common/common.h` | The integer and tick types everything shares. |
| `common/clock.h`, `common/net.h`, `common/part.h` | Time, the voltage on a net, and a part that drives or reads one. |
| `common/faults.h`, `common/random.h` | Named places in a composition where a fault can be attached, what a fault does and when, and the repeatable random numbers behind noise and chance. |
| `common/kline.h` | A K-line: the wired-AND of two ends that send UART characters, the faults of the wire, and a receiver that samples it. |
| `common/irq_line.h` | An interrupt line a device raises and a controller sinks. |
| `common/can_bus.h` | `CanBus`, `CanNode`, the bus `Tap` and `BusFault`. |
| `common/snapshot_io.h` | `put_value`/`get_value` for trivially copyable state. |
| `common/model_gap.h` | `model_gap::warn`: logged once per site, the first time a run touches something the model does not implement. |
| `common/soc_map.h` | A SoC's address map and interrupt wiring as constexpr tables, and the checks that nothing overlaps, no module is left out and no interrupt source is wired twice. |
| `common/run.h` | Why a machine stopped (`Stop`, `StopKind`) and what it watches (`DataWatch`, whose end is exclusive), for every core. |
| `common/debug/target.h` | (`sim_common_debug`) `DebugTarget`: what the debugger in `sims/host/debug` asks of a device. |
| `common/debug/core_target.h`, `common/debug/registers.h` | (`sim_common_debug`) `CoreTarget`, the part of it that is the same on every core, the `DebuggedMachine` concept a core's `Machine` must meet, and a core's registers as a constexpr table. |
| `common/debug/signals.h`, `common/debug/symbols.h`, `common/debug/source.h` | (`sim_common_debug`) The names a debugger uses: the board's signals, the firmware's symbols and its C. |
| `common/engine_diff.h` | `run_engine_diff`: random programs on two engines, each case from its own seed, reporting the first seed that differs. Each core's `engine_diff` tool is its cases. |
| `common/profile.h` | (`sim_common_profile`) `Profile`: what a firmware did while it was watched, and its text. |
| `common/sha256.h` | A constexpr SHA-256: which firmware is which. |
| `common/pcode.h` | P-code, Ghidra's description of an instruction, as constexpr values, and an `Evaluator` that runs it. |
| `common/mmio.h` | `MmioDevice`, a register window on any CPU's bus (values at offsets; the bus does the byte order), and the `BusHost` it sees: the time, the rate, a way to move its next event earlier. |
| `common/timed.h` | `Timed`, a device with behaviour in time, and the `Schedule` a machine syncs them by. |
| `common/jit/code_memory.h`, `common/jit/host_probe.h`, `common/jit/jit_error.h` | (`sim_common_jit`) W^X code memory, the host probe, `JitError`. |

## Behaviour worth knowing

The frame on a simulated bus is the tree's own `helpers::CanFrame`, so what a
simulated controller transmits goes onto a real bus or onto zenoh as it is. A
classic controller model carries `len` 0 to 8; a DLC of 9 to 15, which still
means eight bytes on classic CAN, is not distinguished from 8.

The bus is instantaneous: it hands a frame to every other node in the order they
were attached. A controller that models bus time (arbitration, frame length,
errors) does so on its own side. It asks the sender how its frames wait for the
bus and whose error counter they count on (`sender_queue()`, `transmitter_of()`);
only [flexcan](flexcan.html) does so far.

## Tests

`sim_common_test_timed` checks the schedule's order and its repeated passes;
`sim_common_test_jit_probe` runs generated code on the host;
`sim_common_test_faults` and `sim_common_test_kline` check the fault points and the
K-line; `sim_common_test_soc_map` holds the checks to mistakes made on purpose, and
`sim_common_test_core_target` and `sim_common_test_engine_diff` check the shared debugger half
and the engine comparison. The rest is exercised
through [hc08](hc08.html#tests), [e200](e200.html#tests) and
[gz60](gz60.html#tests).
