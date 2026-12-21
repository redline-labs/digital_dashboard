---
title: grayhill_flash_dump
parent: Tools
---

# grayhill_flash_dump

## Overview

Reads a Grayhill 3K CAN keypad's flash and EEPROM over CAN. It goes through the
keypad's running application over SDO, so the unit never leaves its
application and never sees its bootloader. Like
[pdm_flash_dump](pdm_flash_dump.html), it opens any channel the CAN backends
offer: an adapter here, or a vehicle's bus through
[can_bridge](../nodes/can_bridge.html) and `zenoh:`.

{: .important }
What it reads off a unit is Grayhill's and the unit owner's. It goes in
`dumps/`, which is ignored, and stays out of the tree.

## Running it

```bash
build/tools/grayhill_flash_dump/grayhill_flash_dump dump --channel pcan:0 --out dumps/keypad/
build/tools/grayhill_flash_dump/grayhill_flash_dump dump --channel zenoh:vehicle/can0 --node 21 --out dumps/keypad21/
```

| Option | Meaning |
|---|---|
| `--channel` | Any channel id: `pcan:0`, `socketcan:can0`, `motec:...`, `zenoh:<prefix>`. |
| `--out` | The output directory. |
| `--node` | The keypad's CANopen node ID. Default 10, the factory setting. |
| `--bitrate` | Set the adapter to this rate first. Without it the adapter is left as it is. |
| `--timeout-ms` | How long to wait for an SDO reply. Default 500. |

The exit code is 1 when the application checksum of the dumped flash is bad,
as well as on any failure to read.

## Output

| File | What it is |
|---|---|
| `flash.bin` | All 32 KiB of flash, bootloader included. |
| `eeprom.bin` | All 1 KiB of EEPROM. |
| `manifest.json` | The node, the identity from `0x1018`, whether the application checksum holds, whether the EEPROM asks the bootloader to stay resident, the reads retried, and how long it took. |

## What it sends

The application has a service object, `0x5FFF`. A command written to sub 1
acts on the argument written to sub 2. Two of those commands arm a read: the
argument becomes an address, and each read of sub 2 after that returns the four
bytes at that address and moves on by four. The same object also has commands
that enter the bootloader, reset the unit, write its serial number and board
variant, and erase its EEPROM. The tool's commands are a type with only the two
read values, so it cannot express any of the others.

Before it writes anything to `0x5FFF`, the tool reads `0x1018` and stops unless
the vendor and product are Grayhill's and the 3K keypad's. That matters because
on another device the same object could mean something else entirely.

The address lives in the unit and moves on every read it serves, including a
read whose reply was lost. A retry therefore re-arms the read at the address it
still needs. Asking again would return the next four bytes and leave a dump
that is short by four bytes at that point. Before re-arming, the tool waits out
the timeout once more, so a late reply cannot be taken as the answer to the
next request.

## Tests

| Target | Proves |
| --- | --- |
| `grayhill_flash_dump_test_reader` | Against a fake keypad that serves `0x5FFF` the way the application does: whole flash and EEPROM read back exactly; only the two read commands written; a lost reply and a late reply each retried without a gap; a firmware without the service, a reply of the wrong width and a device that is not a keypad each stop the dump; ranges outside the memory refused with nothing sent; the checksum and boot-flag checks. |
| `canopen_test_channel_bus` | The `can::` channel transport the tool runs on: an SDO exchange over `virtual:`, a poll that keeps to its budget, a dead channel that throws. |

{: .note }
As of 2026-12-21 this tool has been run against a real 3K keypad (node 10, over
a PCAN-USB Pro FD): the whole flash and EEPROM read back with no retries, in
about 9 seconds, and the application checksum held. That unit answered only at
1 Mbit/s, so pass `--bitrate 1000000`; at 500k, 250k and 125k it gave no SDO
reply, which looks the same as a wrong node ID or a dead unit. Only that one
unit has been tried.
