---
title: grayhill3k_sim
parent: Simulators
nav_order: 3
---

# grayhill3k_sim

## Overview

`grayhill3k_sim` runs the firmware of a Grayhill 3K CANopen keypad on an
emulated ATmega32C1 ([avr](avr.html), [atmega32c1](atmega32c1.html)), with the
keys, the indicators and the backlight wired to it as on the board.
`sim serve grayhill3k` puts its CAN on zenoh where `can_bridge` would put a real
keypad's, so [grayhill_keypad](../nodes/grayhill_keypad.html) runs against it
unchanged.

It needs an image of a keypad's flash and one of its EEPROM. Both belong to the
device's maker and are not in the repository; `grayhill_flash_dump` in `tools/`
reads them off a keypad over CAN.

## Running it

```bash
build/sims/app/sim serve grayhill3k --flash /path/to/flash.bin --eeprom /path/to/eeprom.bin
```

| Verb | What it does |
|---|---|
| `serve` | Runs the keypad in real time with its CAN on the bus, and answers agent calls with `--mcp`. |
| `run [FLASH]` | Runs it for `--seconds` (default 2) as fast as the emulator can. Frames go to stdout in candump format, the log to stderr. `--candump-in FILE` sends a log's frames to the keypad, the first at 0.3 s. |
| `study [METHOD [PARAMS]]` | The firmware as C, and what is known about it: names, types, comments. Needs `--flash` only. See [sim study](study.html). |

`serve`'s options (`run` takes the first five):

| Option | Meaning |
|---|---|
| `--flash FILE` | The flash image, raw. Required. |
| `--eeprom FILE` | The EEPROM image, raw. Without it the EEPROM is erased. |
| `--eeprom-out FILE` | Writes the EEPROM to this file at exit, with what the keypad stored in it. |
| `--variant NAME` | The board: `8`, `8b`, `12`, `15` or `20` keys. Default `15`. |
| `--engine interp\|block\|jit` | The CPU engine. Default `jit` on x86-64, `block` elsewhere. |
| `-c FILE` | The serve configuration, below. Optional. |
| `--symbols FILES` | Symbol files for the debugger (ELF or JSON), comma-separated. One that `sim study grayhill3k symbols` wrote has the C as well. |
| `--stepped` | Simulated time moves only when an agent calls `run` or `step`, not with the wall clock. |
| `--allow-write` | Lets agents write memory and registers. |
| `--mcp[=SOCKET]` | The agent control socket; prints `AGENT_READY` when serving. |

The global `--connect` and `--mode` options choose the zenoh session, as for
every tool built on `cli::Program`.

{: .note }
The `--eeprom` image is read and never written. What the keypad stores, a new
node ID for one, survives a simulated reset and is gone when the simulator exits,
unless `--eeprom-out` saves it. Start the next run from that file to see the
keypad after a power cycle.

## Configuration

Every key is optional; an unknown key is an error.

```yaml
can: {name: can0}            # rx_key, tx_key and record_trc as for pdm32_sim
flash: /path/to/flash.bin
eeprom: /path/to/eeprom.bin
eeprom-out: /path/to/after.bin
variant: "15"
engine: jit
stepped: false
```

## Topics

| Key | Schema | Direction |
|---|---|---|
| `vehicle/can0/rx` | `CanFrame` | The keypad's frames. `timestampUs` is simulated time since power-on. |
| `vehicle/can0/tx` | `CanFrame` | Frames for the keypad. Classic CAN only. |
| `nodes/grayhill3k_sim/health` | `NodeHealth` | As every node publishes. |

## Driving it from an agent

Under the [agent control](../developing/agent-control.html) MCP server it is
launched like any app:

```text
app_launch(app="grayhill3k_sim",
           extra_args=["--flash", "/path/to/flash.bin", "--eeprom", "/path/to/eeprom.bin"])
```

| Tool | Method | What it does |
|---|---|---|
| `sim_press_key` | `key.press`, `key.set` | Presses a key for a while (0.1 s), or holds it down and lets it go. Keys count from 1. |
| `sim_leds` | `leds` | The three indicators of every key, and the brightness of the indicators and of the backlight, 0 to 1. |
| `sim_status` | `status` | Time, bit rate, frame counts. |
| `sim_io` | `io` | Every key, indicator and brightness by name (`key[1]`, `led[1].2`): value, unit, and the range of what can be set. `sim_read` and `sim_write` take the same names. |
| `sim_can_send`, `sim_can_recv` | `can.send`, `can.recv` | Frames, without going through zenoh. |

`keys` (through `app_call`) lists the keys that are down. The debugger is the
one every simulator has. Its addresses are bytes: the flash from 0, the data
space from 0x800000 and the EEPROM from 0x810000, as in an AVR ELF file.

An indicator counts as lit while its row is refreshed, so the answer is what an
eye would see and not the state of a pin at one instant.

## What is real and what is not

The firmware, its boot loader included, is the keypad's own: CANopen, debouncing
and dimming are what the device does. The wiring of the five key layouts is a
table in `sims/boards/grayhill3k/board/wiring.h`, checked at compile time. Only
the 15-key layout has been run with firmware, as of 2026-12-22; the others are
untested for want of an image.

Stuff bits and bus errors are not simulated, so a frame takes slightly less time
than on a real bus and the keypad never goes error-passive or bus-off.

## Speed

On an x86-64 server core the 15-key firmware runs at about 950 times real time
on the JIT, against 36 on the interpreter. `serve` runs in real time and uses
a fraction of a percent of a core for the CPU itself. `grayhill3k_bench
--flash FILE --eeprom FILE` measures it.

## Tests

`grayhill3k_test_board` needs no image. `grayhill3k_test_firmware` and
`grayhill3k_test_serve` run the firmware, and skip unless the build was
configured with `-DGRAYHILL3K_FLASH=...` and `-DGRAYHILL3K_EEPROM=...`, images
of a 15-key keypad.

`grayhill3k_test_reconfigure` needs the same images, of a keypad at node 10 and
1 Mbit/s. It applies
[`grayhill_keypad_reconfigure`](../nodes/grayhill_keypad.html)'s example to the
firmware and powers a second keypad up from the EEPROM that leaves. Given
`-DGRAYHILL3K_EEPROM_CONFIGURED=...` too, the EEPROM of a keypad already set up
that way, it checks that the two differ in the serial number alone.

## Troubleshooting

**It exits with "no flash".** Pass `--flash`, or put `flash:` in the config.

**"the firmware shifts N indicators a row and this board has M".** The EEPROM
says how many keys the keypad has, and it disagrees with `--variant`, or no
EEPROM image was given.

**The keypad answers nothing.** Its node ID and bit rate are the ones in the
EEPROM image. `sim_status` shows the bit rate; the boot-up frame, `0x700` plus
the node ID, shows the ID.
