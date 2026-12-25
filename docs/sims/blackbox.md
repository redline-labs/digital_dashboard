---
title: blackbox_sim
parent: Simulators
nav_order: 3
---

# blackbox_sim

## Overview

`blackbox_sim` runs the firmware of a Turbosmart Black Box (TS-0305-1001, an
electronic wastegate controller) on an emulated Infineon XC2331D
([c166](c166.html), [xc2300d](xc2300d.html)), with its settings EEPROM, its
analog and PWM inputs and the serial port behind its USB connector.
`sim serve blackbox` puts its CAN on zenoh where `can_bridge` would put a real
unit's.

It needs the flash read off a unit. That belongs to the device's maker and is
not in the repository.

There is no wastegate behind it yet: the motor outputs drive nothing, and a
position stays where an agent puts it.

## Running it

```bash
export BLACKBOX_DUMP=/path/to/dump    # flash_C00000.bin, flash_C10000.bin, ...
build/sims/app/sim serve blackbox
```

| Verb | What it does |
|---|---|
| `serve` | Runs the box in real time with its CAN on the bus, and answers agent calls with `--mcp`. |
| `run [DUMP]` | Runs it for `--seconds` (default 2) as fast as the emulator can. Frames go to stdout in candump format, the log to stderr. `--candump-in FILE` sends a log's frames to the box, the first at 0.3 s. |
| `decompile ADDRESS...` | The functions at these flash addresses (hex) as C. `--dump DIR` as below; `--names FILE` names functions, one line each: address, one other character, name. `--volatile ADDRESSES`: below. |

`decompile` uses Ghidra's decompiler on the simulator's own definition of the
instructions. Where a function reaches one that is not described (a MAC, or PSW
read as a word), the C says `halt_unimplemented()`. Give words in memory that an
interrupt handler changes to `--volatile`, comma-separated: without it, a loop
that waits for one is taken to be endless and what follows it is left out.

`serve`'s options (`run` takes the first four):

| Option | Meaning |
|---|---|
| `--dump DIR` | The directory of the flash dump. Default `$BLACKBOX_DUMP`. |
| `--eeprom FILE` | The EEPROM image, 512 bytes. Default `$BLACKBOX_EEPROM`; without either the EEPROM is erased. |
| `--eeprom-out FILE` | Writes the EEPROM to this file at exit, with what the box stored in it. |
| `--engine interp\|block\|jit` | The CPU engine. Default `jit` on x86-64, `block` elsewhere. |
| `-c FILE` | The serve configuration, below. Optional. |
| `--symbols FILES` | Symbol files for the debugger (ELF or JSON), comma-separated. |
| `--stepped` | Simulated time moves only when an agent calls `run` or `step`, not with the wall clock. |
| `--allow-write` | Lets agents write memory and registers. |
| `--mcp[=SOCKET]` | The agent control socket; prints `AGENT_READY` when serving. |

The global `--connect` and `--mode` options choose the zenoh session, as for
every tool built on `cli::Program`.

{: .note }
The `--eeprom` image is read and never written. Settings the box stores survive a
simulated reset and are gone when the simulator exits, unless `--eeprom-out`
saves them.

## Configuration

Every key is optional; an unknown key is an error.

```yaml
can: {name: can0}            # rx_key, tx_key and record_trc as for pdm32_sim
dump: /path/to/dump
eeprom: /path/to/eeprom.bin
engine: jit
stepped: false
```

## Topics

| Key | Schema | Direction |
|---|---|---|
| `vehicle/can0/rx` | `CanFrame` | The box's frames. `timestampUs` is simulated time since power-on. |
| `vehicle/can0/tx` | `CanFrame` | Frames for the box. Classic CAN only. |
| `nodes/blackbox_sim/health` | `NodeHealth` | As every node publishes. |

With default settings the box runs its bus at 1 Mbit/s, sends identifiers 0x100
to 0x106 a hundred times a second, and listens on 0x110 and 0x111. It follows a
target from 0x110 only after its target source setting has been changed to CAN,
over the serial port. The other traffic and the settings protocol are not
documented here.

{: .warning }
Extended identifiers 0x900 to 0x903 make the firmware write calibration to its
EEPROM. On a simulator that costs nothing; do not carry a script that sends them
over to a real unit.

## Driving it from an agent

Under the [agent control](../developing/agent-control.html) MCP server it is
launched like any app, and the dump can come from the environment:

```text
app_launch(app="blackbox_sim", extra_args=["--dump", "/path/to/dump"])
```

| Tool | Method | What it does |
|---|---|---|
| `sim_inputs` | `inputs` | What is on every input, by name. |
| `app_call` | `input.set` | `{input, value}`: volts, amperes, hertz or a duty from 0 to 1. |
| `app_call` | `serial`, `serial.send` | What the serial port sent since an index, and bytes into it, as hex. |
| `sim_status` | `status` | Time, resets, EEPROM writes, the CAN controller's counters. |
| `sim_can_send`, `sim_can_recv` | `can.send`, `can.recv` | Frames, without going through zenoh. |

The inputs are `supply.v`, `sensor_supply.v`, `board.temperature.v`, and for
each gate (1 and 2) `gate[1].position.v`, `.enable.v`, `.temperature.v`,
`.current.a`, `.pwm.hz` and `.pwm.duty`. The debugger is the one every simulator
has, with the 24-bit addresses of the C166.

## What is real and what is not

The firmware is the unit's own. What is wired to which pin is not from a
schematic: it was found by moving one input at a time and watching the unit's own
report over the serial port (`sims/boards/blackbox/board/wiring.h`). The scales
are that report's value for each converter count, so they are the firmware's idea
of the input and not a measurement of the board. The three temperatures are
volts at the converter.

One dump has been run, as of 2026-12-24, and nothing has been compared with a
real unit. The EEPROM of that unit was not read, so the box starts on its
firmware's defaults.

Stuff bits and bus errors are not simulated, so a frame takes slightly less time
than on a real bus and the box never goes error-passive or bus-off.

## Speed

On an x86-64 server core the firmware runs at about 190 times real time on the
JIT, against 7 on the interpreter and 11 on the block engine. `blackbox_bench`
measures it. A simulated second is some 7 million instructions, 4000 interrupts
and 17,000 PEC transfers; about half the time goes to those last two.

## Tests

`blackbox_test_board` needs no image. `blackbox_test_firmware` and
`blackbox_test_serve` run the firmware, and skip unless the build was configured
with `-DBLACKBOX_DUMP=...`.

## Troubleshooting

**It exits with "no flash dump".** Pass `--dump`, put `dump:` in the config, or
set `BLACKBOX_DUMP`.

**It ignores the target on CAN.** The target source setting is not CAN. An erased
EEPROM means defaults, which take the target from the inputs.
