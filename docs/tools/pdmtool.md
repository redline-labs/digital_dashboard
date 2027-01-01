---
title: pdmtool
parent: Tools
redirect_from: /tools/pdm_flash_dump.html
---

# pdmtool

## Overview

A MoTeC PDM's configuration without PDM Manager: checks and compiles a `.pdm`
file, programs it into a unit over CAN, and reads it back out. The files stay
PDM Manager's and so do the bytes in the unit, so either program can carry on
where the other stopped. There is no editor yet.

It also dumps a unit's flash and RAM, for the [simulator](../sims/pdm32.html).

{: .important }
What it reads off a unit is MoTeC's and the unit owner's. Put it in `dumps/`,
which is ignored, and keep it out of the tree.

## On files

```bash
build/tools/pdmtool/pdmtool check configs/motec_pdm/example.pdm
```

| Verb | What it does |
|---|---|
| `check FILE...` | Reports errors, and how much of the PDM the file uses. |
| `format [--check] FILE...` | Rewrites files exactly as PDM Manager saves them, so that git shows only real changes. |
| `compile FILE [--out IMAGE]` | Makes the flash image, with the file stored behind it. |
| `unpack IMAGE [--out FILE]` | Gets the `.pdm` file back out of an image. |
| `cal-header BLOCK` | Turns a dumped current calibration into the header the simulator compiles in. |

`check`, `compile` and `flash` refuse some things PDM Manager lets through, such
as a comparison with `> 255`, which is never true.

`configs/motec_pdm/example.pdm` is an illustration. It shows switches, a fan
with hysteresis that fails on, a flashing light and a CAN message. No car is
wired like it.

## On a unit

```bash
build/tools/pdmtool/pdmtool status --channel pcan:0
build/tools/pdmtool/pdmtool flash my.pdm --channel pcan:0
```

| Verb | What it does |
|---|---|
| `scan` | Lists the PDMs on the bus. |
| `status` | Model, firmware, whether it runs or why not, and whether a password locks it. |
| `pull --out FILE --raw IMAGE` | Reads the configuration out, as the `.pdm` file, the image, or both. |
| `verify FILE` | Exits 0 if the unit runs this configuration and 1 if it runs another. |
| `dump --out DIR` | Reads the flash and RAM. |
| `flash FILE` | Programs a configuration. The only verb that changes a unit. |

| Option | Meaning |
|---|---|
| `--channel` | Any channel id: `pcan:0`, `socketcan:can0`, `motec:...`, `zenoh:<prefix>`. |
| `--serial` | The unit's serial number. Needed only if there are several. |
| `--bitrate` | Default 1000000, which is what a PDM uses. |

If no unit is found, check its power, the wiring and the bit rate.

## What flash does

1. Compiles the file, and refuses it if it has problems.
2. Checks the unit: its model, its firmware (1.9x), and that no password locks
   it.
3. Saves what is in the unit to `pdm_backups/<serial>/<time>/` in the data
   directory. `--backups DIR` puts it elsewhere. This cannot be skipped.
4. Asks. `--yes` answers for you.
5. Halts the unit, erases, writes, reads everything back, restarts it, and
   checks that it accepted the configuration.

{: .warning }
Every output is off from step 5 until the unit has restarted. Do not do this
with the engine running.

If it is interrupted, the outputs stay off. Run it again. To go back to what was
there, flash the backup's `config.bin`.

`flash` refuses `zenoh:` channels. A bridged bus can go away halfway, and whoever
programs a PDM should be next to it. Every other verb takes them.

An image that has no `.pdm` file stored in it, and no `manifest.json` beside it,
does not say which model it is for. Give `--type PDM32`.

## What a dump holds

`dump` takes `--range FROM-TO` (hex, inclusive, repeatable), `--with-rom` for the
microcontroller's own monitor ROM, and `--timeout-ms`. A backup has the same
files, but only of the factory data and from the configuration to the calibration.

| File | What it is |
|---|---|
| `image.s19` | Every byte read, as S-records. Gaps not read are absent. |
| `manifest.json` | The unit, the ranges read, the request types sent, the reads retried, and each block's check. |
| `config.bin` | The configuration and the file stored behind it. `flash` takes it. |
| `config.pdm` | The file that was stored, if there was one. |
| `current_cal.bin` | The current calibration. |
| `factory.bin` | The factory block. |
| `bootloader.bin` | The bootloader, which is not in PDM Manager's firmware image. |

A dump makes three kinds of request: open a session, read memory, and the flow
control a read needs. None of them changes flash.

## The calibration header

```bash
build/tools/pdmtool/pdmtool cal-header dumps/unit/current_cal.bin \
    > sims/boards/pdm32/config/current_cal_dumped.h
```

It refuses a block whose header, length or CRC is wrong.

## Tests

| Target | Proves |
| --- | --- |
| `pdmtool_test_files` | The verbs on files, run as command lines, with broken files too. |
| `pdmtool_test_flash` | Against a fake unit: the backup is on disk before the question, a "no" changes nothing, a backup can be flashed back. |
| `pdmtool_test_cal_header` | The generator reproduces the committed header byte for byte. |
| `pdmtool_test_sim` | Against MoTeC's firmware in the simulator: the example is flashed and does what it says, and every reading verb works over `zenoh:` without touching the flash (slow). |

{: .note }
Reading has been run against a real PDM32. Programming has only been run against
the simulator so far.
