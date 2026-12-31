---
title: racegrade_tc8_sim
parent: Simulators
nav_order: 4
---

# racegrade_tc8_sim

## Overview

`racegrade_tc8_sim` runs the firmware of a RaceGrade TC8, an eight-channel
thermocouple amplifier with a CAN output, on an emulated Freescale MC9S12P32
([hcs12](hcs12.html), [mc9s12p](mc9s12p.html)). Its thermocouples, supply and
board temperature are set by name. `sim serve racegrade_tc8` puts its CAN on
zenoh where `can_bridge` would put a real unit's, so the
[racegrade_tc8](../nodes/racegrade_tc8.html) node decodes it unchanged.

It needs the flash read off a unit. That belongs to the device's maker and is
not in the repository.

## Running it

```bash
build/sims/app/sim serve racegrade_tc8 --flash /path/to/flash.bin
build/nodes/racegrade_tc8/racegrade_tc8 &
build/nodes/inspect/inspect echo nodes/racegrade_tc8/inputs
```

| Verb | What it does |
|---|---|
| `serve` | Runs the TC8 in real time with its CAN on the bus, and answers agent calls with `--mcp`. |
| `run [FLASH]` | Runs it for `--seconds` (default 2) as fast as the emulator can. Frames go to stdout in candump format, the log to stderr. `--candump-in FILE` sends a log's frames to the box, the first at 0.3 s. `--profile FILE` writes down what the firmware did, for `study`. |
| `study [METHOD [PARAMS]]` | The firmware as C, and what is known about it: names, types, comments. Needs `--flash` only. See [sim study](study.html). |

`serve`'s options (`run` takes the first four):

| Option | Meaning |
|---|---|
| `--flash FILE` | A raw image of the P-Flash, 32768 bytes from `$8000`. Required. |
| `--dflash FILE` | A raw image of the D-Flash, 4096 bytes. Without it the D-Flash is erased. |
| `--flash-out FILE` | Writes the flash to this file at exit, with the settings the box stored in it. |
| `--engine interp\|block\|jit` | The CPU engine. Default `jit` on x86-64, `block` elsewhere. |
| `-c FILE` | The serve configuration, below. Optional. |
| `--symbols FILES` | Symbol files for the debugger (ELF or JSON), comma-separated. One that `sim study racegrade_tc8 symbols` wrote has the C as well. |
| `--stepped` | Simulated time moves only when an agent calls `run` or `step`, not with the wall clock. |
| `--allow-write` | Lets agents write memory and registers. |
| `--mcp[=SOCKET]` | The agent control socket; prints `AGENT_READY` when serving. |

{: .note }
The `--flash` image is read and never written. Settings the box stores survive a
simulated reset and are gone when the simulator exits, unless `--flash-out`
saves them.

## Configuration

Every key is optional; an unknown key is an error.

```yaml
can: {name: can0}            # rx_key, tx_key and record_trc as for pdm32_sim
flash: /path/to/flash.bin
dflash: /path/to/dflash.bin
engine: jit
stepped: false
```

## Topics

| Key | Schema | Direction |
|---|---|---|
| `vehicle/can0/rx` | `CanFrame` | The box's frames. `timestampUs` is simulated time since power-on. |
| `vehicle/can0/tx` | `CanFrame` | Frames for the box. Classic CAN only. |
| `nodes/racegrade_tc8_sim/health` | `NodeHealth` | As every node publishes. |

The bus runs at 1 Mbit/s. The unit whose flash was tried sends the MoTeC E888
format on `0x0F0` and `0x0F1`, 600 to 800 frames a second.

### Changing its settings

The maker's specification sheet
([RG_SPEC-0024](https://cdn.shopify.com/s/files/1/0798/0249/files/RG_SPEC-0024_TC8_to_CAN.pdf))
gives three messages on `0x008` that change the format, the rate and the CAN id.
The firmware takes them here as well and stores the result in its flash. For
format 4 (0.1 °C) at 20 Hz on `0x345`:

```text
(0.300000) can0 008#0152475443380500
(0.400000) can0 008#024D534746540401
(0.500000) can0 008#0343414E49440345
```

```bash
build/sims/app/sim run racegrade_tc8 --flash flash.bin --candump-in program.log --flash-out changed.bin
```

## Driving it from an agent

Under the [agent control](../developing/agent-control.html) MCP server it is
launched like any app:

```text
app_launch(app="racegrade_tc8_sim", extra_args=["--flash", "/path/to/flash.bin"])
```

`sim_io` lists the named signals, and `sim_read` and `sim_write` take them:

| Signal | Meaning |
|---|---|
| `tc[1].c` to `tc[8].c` | The temperature at a thermocouple's tip, in °C. |
| `tc[1].open` to `tc[8].open` | 1: nothing is connected. |
| `tc[1].v` to `tc[8].v` | What the converter sees, in volts. Read only. |
| `supply` | The supply, in volts. |
| `board.c` | The temperature of the board, in °C. |

The debugger is the one every simulator has. Every module's registers have names
in it, such as `can.RFLG` and `tim.TCNT`.

## Working out the firmware

```bash
build/sims/app/sim study racegrade_tc8 --flash flash.bin worklist
build/sims/app/sim run racegrade_tc8 --flash flash.bin --seconds 5 --profile idle.profile
build/sims/app/sim study racegrade_tc8 --flash flash.bin runs.add '{"name": "idle", "path": "idle.profile"}'
```

What is found out belongs to the code at `$C000` to `$FFFF`. The settings are in
front of it, so changing them over CAN leaves the same firmware with the same
annotations. [hcs12](hcs12.html#the-decompilers-half) says what the decompiler
makes of this compiler's code and what it cannot.

## What is real and what is not

The firmware is the unit's own, with that unit's calibration. The analog side is
fitted to it: which pin is which input was found by moving one voltage at a time
and watching the frames, and the amplifier's gain and offset and the thermistor's
values are round numbers that match what the firmware reports. A set temperature
comes back within about 2 °C from 0 to 1000 °C. Below 0 °C the amplifier's output
is at ground and the reading stays there.

An open input is at the top of the amplifier's range. The maker says that it reads
1050 to 1250 °C, and it does.

One dump has been run, as of 2026-12-31, and nothing has been compared with a
real unit on a bench. Bus errors are not simulated, so the box never goes
error-passive or bus-off.

## Speed

On an x86-64 server core the firmware runs at 46 times real time on the JIT,
against 5 on the interpreter and 8 on the block engine. `racegrade_tc8_bench
--flash FILE` measures it. That is fewer times than the keypad or the PDM32
reach, because this CPU runs at 32 MHz where theirs run at 8, and the firmware
never sleeps: it takes 142,000 interrupts a second, one for each conversion of its
ADC. In CPU cycles it is 1.5 billion a second.

## Tests

`racegrade_tc8_test_board` needs no image. `racegrade_tc8_test_firmware` and
`racegrade_tc8_test_serve` run the firmware against the specification sheet and
the E888 DBC, and skip unless the build was configured with
`-DRACEGRADE_TC8_FLASH=...`.

## Troubleshooting

**`the P-Flash is 32768 bytes, not ...`** The image is the 32 KB the CPU sees at
`$8000` to `$FFFF`, raw. An S-record file has to be converted first.

**`model gap: mmc: PPAGE=$00` in the log.** The firmware turns to a page this part
does not have and reads nothing from it. It is expected.
