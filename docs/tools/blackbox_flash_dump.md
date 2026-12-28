---
title: blackbox_flash_dump
parent: Tools
---

# blackbox_flash_dump

## Overview

Reads the flash of a Turbosmart Black Box (TS-0305-1001) over its USB
connector. It goes through the ROM bootloader of the Infineon XC2331D inside, so
no debug probe is needed, and it has no command that erases or programs flash.
The result is what [blackbox_sim](../sims/blackbox.html) runs.

Unlike [pdm_flash_dump](pdm_flash_dump.html) and
[grayhill_flash_dump](grayhill_flash_dump.html) it talks to a serial port, not a
CAN channel.

{: .important }
What it reads off a unit is Turbosmart's and the unit owner's. It goes in
`dumps/`, which is ignored, and stays out of the tree.

## Running it

First see that the unit is there. This disturbs nothing:

```bash
build/tools/blackbox_flash_dump/blackbox_flash_dump ping --port /dev/ttyUSB0
```

Then, with the **engine off**:

```bash
build/tools/blackbox_flash_dump/blackbox_flash_dump dump --port /dev/ttyUSB0 --enter --out dumps/blackbox/
build/sims/app/sim run blackbox dumps/blackbox/
```

{: .warning }
While the chip is in its bootloader nothing controls the wastegate valves. That
lasts until the next power cycle, and the tool cannot end it.

| Verb | What it does |
|---|---|
| `ping` | Asks the running firmware for its version, hardware version and serial number, or why the application is not running. |
| `probe` | Checks that the chip is in its bootloader. |
| `info` | Reads the chip's IDs and whether its flash is read-protected. |
| `dump` | `info`, then all 160 KB twice, compared. About 6 minutes at the default rate. |
| `peek ADDRESS LENGTH` | Reads any range: `peek BF0000 256`. A hex dump, or a file with `--out`. |

| Option | Meaning |
|---|---|
| `--port` | The serial port: `/dev/ttyUSB0`, or `/dev/cu.usbserial-XXXX` on macOS. |
| `--enter` | Has the firmware restart into the bootloader. Not for `ping`. |
| `--baud` | The bootloader's rate: 2400, 4800, 9600 (default) or 19200. |
| `--out` | `dump`: the output directory, which may not hold a dump already. `peek`: a file. |

Without `--enter` the tool asks you to reset the unit by hand. For that, TRST has
to be high as the unit powers up: with the power off, fit a 1.5k resistor from TRST to
VDDPB, pin 1 to pin 6 of the 2x3 debug header. Take it out again to boot normally.
Either way, every run needs a power cycle before the next.

`peek` can read peripheral registers too, and reading some of them changes their
state.

## Output

| File | What it is |
|---|---|
| `flash_C00000.bin`, `flash_C10000.bin`, `flash_C20000.bin`, `flash_C40000.bin` | The four flash ranges: 60, 64, 4 and 32 KB. `C0F000` to `C0FFFF` is reserved by the chip and is not read. |
| `manifest.json` | The chip's IDs and flash status, the reads retried, and how long it took. |
| `MISMATCH_pass1_*.bin`, `MISMATCH_pass2_*.bin` | Written instead when the two passes differ. The exit code is then 1. |

The settings EEPROM is a separate chip and is not read.

## What it sends

The ROM measures the baud rate from a `00`, answers `D5`, takes 32 bytes and runs
them. Those are Infineon's example loader, which takes 224 more: a small server
that reads memory. Both are assembled at compile time from
`blackbox_flash_dump/payload.h`. They run from RAM and are gone at the next reset.

Each request carries an address and a length, and the sum at the end of its
reply covers both, so a reply to something else is never taken for the answer. A
failed read is tried twice more, after the line has been silent for a while.

If read protection is active the tool stops. It never sends a password: after a
wrong one the chip refuses all others until a reset.

`--enter` sends one fixed frame to the firmware. The same command with another
number in it writes a setting, so the frame is a constant and is never built from
parts.

## Tests

| Target | Proves |
| --- | --- |
| `blackbox_flash_dump_test_loader` | Against the emulated XC2331D, whose core runs the same machine code a unit is sent: the whole flash reads back, both ends never drive the wire at once, and a corrupt, lost, cut or late reply is read again. A chip that never flags the echo of a byte it sent does not stop the server. A trapped server, an unplugged adapter and a chip outside its bootloader each end with their own message. |
| `blackbox_flash_dump_test_replies` | The firmware's replies, scripted: with and without an echo, malformed, refused. |
| `blackbox_flash_dump_test_firmware` | `ping` and `--enter` against the box's own firmware on the simulated box, as far as the reset. Skips unless the build was configured with `-DBLACKBOX_DUMP=...`. |

{: .note }
Run against a real unit on 2026-12-28, over its USB connector with `--enter`: the
dump was byte for byte the one the Python tool it was written from had made. Not
tried on one: entering by the TRST resistor.

## Troubleshooting

**"only our own echo came back" from `ping`.** The unit has no 12 V. USB alone
does not run it.

**"only our own echo came back" from the other verbs.** The wire works but the chip
is not in its bootloader. Without `--enter`, suspect the TRST resistor.

**"no answer from the bootloader, and no echo".** The wrong port, or the DIP
switches are not as shipped (1 on, 2 off).

**`--enter` is not acknowledged.** The firmware has to be running. After an earlier
run, power-cycle first.
