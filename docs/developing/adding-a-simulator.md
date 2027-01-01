---
title: Adding a simulator
parent: Developing
nav_order: 4.5
---

# Adding a simulator

A simulator runs a device's own firmware on an emulated processor and puts the
device on the topics the real one's bridge would. What exists, and how to run
it, is in [Simulators](../sims/index.html); this page is for adding a board, and
the SoC and the core under it when the tree does not have them yet.

## The layers

`sims/` is sorted by what a thing is, and each layer links only to those below
it.

| Directory | What goes there | Example |
|---|---|---|
| `boards/<name>` | a whole product: its SoC, the parts on the PCB, what is wired to them | `grayhill3k` |
| `soc/<part>` | fixed silicon: a core, its on-die modules at their addresses, the boot ROM's work | `atmega32c1` |
| `peripherals/<ip>` | on-die or soft IP that more than one SoC carries | `flexcan` |
| `devices/<part>` | a part on a PCB | `spi_nor` |
| `cpu/<core>` | an instruction set and the engines that run it | `avr` |
| `common`, `host` | what all of them are wired from, and what every board is served by | |

Start from the top: a board on a SoC the tree has is one directory and a few
lines elsewhere. Something moves to `peripherals/` when a second SoC needs it,
and is generalised as far as those two need.

Nothing is configured at run time that is fixed in the product. A different part
or a respin of a PCB is a new type, or a row in a constexpr table of variants as
the keypad's `kVariants` is. That is what lets the compiler check the wiring.

## A board

`sims/boards/grayhill3k` is the smallest complete one.

`board/` is the hardware. `wiring.h` says in constexpr tables which pin goes
where, with a `static_assert` for what would otherwise fail silently, such as two
functions on one pin. `signals.h` is a table of `common::Signal`: everything on
the board that has a name, how to read it, and how to set it if it can be set.
The debugger, the `io` method and `sim list` all read that table. A model of the
world outside (a load, a motor) goes in `plant/` beside it.

`top/` is the board as the rest of the tree takes it. `target.h` derives from the
SoC's debugger target and adds the signals and the power-on. `spec.h` has a class
derived from `common::Board` and the `BoardSpec`:

```cpp
inline constexpr common::BoardSpec kSpec{
    .name = "grayhill3k",
    .summary = "A Grayhill 3K CANopen keypad running a real one's firmware",
    .options = kOptions,        // --flash, --eeprom, ...; also the keys of a serve config
    .can = kCanPorts,           // {"CAN", "can0"}: a port, and the bus it is on by default
    .serial = {},
    .signals = kSignalInfos,
    .make = [](const common::BoardSettings& settings) -> std::unique_ptr<common::Board> { ... },
    .notes = "...",             // what an agent needs to know and cannot read off the rest
};
static_assert(common::board_is_sound(kSpec));
```

`make` throws `common::SettingsError` when the user asked for something
impossible and `std::runtime_error` when something failed, with the file's name
in the message. `serve`, `run`, the config file, the CAN bridge onto zenoh and
the shared agent methods are made from the spec, so a board has no socket, topic
format or argument parser of its own. Methods only this board has go in
`add_methods`.

Then it is named in these places:

1. `verbs.h`: `common::kBoardVerbs<kSpec>`, and any verb beyond `serve` and `run`.
2. `sims/app/boards.h`: `kSpec` in `kBoards`, the verbs in `kBoardVerbs`. A board
   in the first without both verbs in the second does not compile.
3. `sims/CMakeLists.txt`, and the link lines in `sims/app/CMakeLists.txt`.
4. `docs/sims/<name>.md` and its row in the section's index.

The MCP server reads `sim list --json` and needs no edit.

`board/`, `plant/` and `config/` include only themselves; `top/` may include them
all. The CMake targets do not check that inside a board, so after moving files
run `python3 sims/tools/check_layers.py`.

## A SoC

A SoC wires itself from tables in its `map.h`. `sims/common/include/common/soc_map.h`
has the row types and the checks. `Module` is an enum of what the part has.

On a CPU whose modules each have a window of the address space, a `Window` row is
one of a module's register windows and a `StubWindow` one of a module that is not
modelled, with the values its status registers must read. `mpc55xx/map.h` is the
example. On the AVR and the C166, whose modules share one register area, a
`Placement` lists a module's registers and which accesses the device hears of;
the engines read the rest as plain storage. `atmega32c1/map.h` is the example.

`soc.cpp` maps the devices by walking the table, with a `switch` over `Module`
that has no `default:`, and `common::connect` wires the interrupt lines from a
table of `IrqRoute`. (On the AVR and the C166 the interrupts are the core's own,
and `map.h` checks their table in the same way.) A device never maps itself, because the checks see only what
is in a table:

```cpp
static_assert(common::are_disjoint(kOnChip), "two of the MPC5554's areas overlap");
static_assert(common::has_every_module(kWindows, Module::EsciA), "a module has no registers");
static_assert(common::sources_are_sound(kInterrupts, 8, Intc::kSources), "an interrupt source is wired twice");
```

What the boot ROM does before the firmware's first instruction is the SoC's work.
The ROM itself is the vendor's and is not run.

IP from `peripherals/` takes what differs between parts as a constexpr
description that the SoC supplies. For FlexCAN that is `Variant`: how many
buffers, which control bits exist, which buffers share an interrupt line.

A device keeps time in the machine's ticks through `common::Timed`: it says when
its next event is and brings itself up to a given time when asked. All its state
goes through `save` and `load`, because the debugger's snapshots are the whole
device. Where the firmware reaches something the model does not do, call
`model_gap::warn`. It logs once per place, and it is how a missing piece is found
without tracing the firmware.

## A core

`sims/cpu/avr` is the smallest, and the one to follow.

What an instruction does is written once, over a domain that decides what a value
is (`avr/semantics.h`, `c166/semantics.h`, `hc08/semantics.h`,
`e200/semantics.h`, `armv7/semantics.h`, `mcore/semantics.h`): numbers for the
interpreter, the JIT's intermediate form, P-code for the decompiler. The
M·CORE's JIT has one translator for x86-64 and AArch64, which finds the native
operation for the effect that the description gives an instruction. The AArch64
JITs of the ARMv7 and the e200 are older than that and have their own account.
Start a new core with one description; adding it afterwards touches every engine.

A core has three engines with one contract: the interpreter, a loop over decoded
blocks, and a JIT on top of `sim_common_jit`. The first is enough to begin with.
Each new one is held to it by an `engine_diff` tool on `common/engine_diff.h`,
which runs random programs on both and compares them after every slice. Register
a run with an engine broken on purpose as well, which the tool must catch.

{: .warning }
Engines that share one description agree with each other even where it is wrong.
Each operation needs vectors from the processor's manual, as in
`avr/tests/test_semantics.cpp`.

For the decompiler a core adds its registers and its compiler's calling
conventions as a constexpr `decompile::Language` (`avr/language.h`), and a
`decompile::Program` that hands over instructions. A board adds a `study.cpp`,
which says where the chip's registers and its RAM are. If its pointers are near,
the core's `Target` overrides `data_address()` and `pointed_to()`; without them
the debugger reads another memory and shows a plausible wrong value.

For `run --profile`, which `sim study` shows beside the C, a core derives its
recorder from `common::Recorder` and its target from `common::RecordingTarget`
(`hcs12/recorder.h`). A run that is recorded has to end as one that is not, which
its `engine_diff` checks.

Its half of the debugger is `target.h`: a class derived from
`common::CoreTarget`, given a constexpr `CoreInfo` and a table of registers. The
machine has to meet the `DebuggedMachine` concept, so a missing member is a
compile error that names it. What is left for the core is what differs: the
program counter, the stack, the return addresses, a byte of memory, decoding, and
one step. `Engine`, `StopKind` and `DataWatch` come from `common/`; a core does
not define its own.

## Firmware

No target code is in the tree, nor anything derived from it: no images, dumps,
disassembly, symbol lists or tables copied out of a unit. The one exception is
the PDM32, whose `pdm_v191.symbols.json`, `scan_table.inc` and
`current_cal_dumped.h` came from the vendor's firmware or from a unit and stay
for now. It is not a precedent.

An image is named on the command line, by an option in the board's spec, and
never by an environment variable. What a simulator knows of the hardware is
written from the data sheet, the manual or a measurement, and the comment says
which.

## Tests

A board's tests come in two kinds. The first needs no image: small programs the
test assembles itself, run on the whole board. The core has an assembler for
this where the board tests need one. These cover the wiring and the devices, and
they are what runs on a machine without firmware.

The second runs the real firmware. The test declares each image as a
`mctest::Option` (`grayhill3k/tests/images.h`), CMake passes it from a cache
variable, and the test skips when it is empty:

```cmake
set(GRAYHILL3K_FLASH "" CACHE FILEPATH "a raw image of a Grayhill 3K keypad's flash")
add_project_test(TARGET grayhill3k_test_firmware LABELS grayhill3k unit ARGS "--flash=${GRAYHILL3K_FLASH}")
```

A green run therefore does not say that the firmware ran: read ctest's list of
skipped tests, and say in the commit which images you had.

Check a device's timing and odd cases against a real part where there is one, and
write down in the test what was measured and when. A test written from the same
reading of the manual as the model passes where both are wrong.
