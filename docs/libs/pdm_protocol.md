---
title: pdm_protocol
parent: Libraries
---

# pdm_protocol

## Overview

Talks to a MoTeC PDM over CAN the way PDM Manager does: finds units, reads their
memory, and replaces their configuration. Reading and programming are separate
classes. `ReadSession` has no request that erases or writes, so code that holds
one cannot change a unit by mistake.

It knows nothing of what a configuration means; that is
[pdm_config](pdm_config.html).

## Public headers

| Header | |
| --- | --- |
| `pdm_protocol/link.h` | `Link`: send, receive and the time. `ChannelLink` is one over any `can::Channel`. |
| `pdm_protocol/read_session.h` | `discover`, `ReadSession`, and the address ranges that are safe to read. |
| `pdm_protocol/programmer.h` | `Backup`, `check_unit`, `Programmer`: the only code in the tree that can change a PDM. |
| `pdm_protocol/wire.h` | The frames, `constexpr`. |
| `pdm_protocol/error.h` | `ProtocolError`, and `NoAnswer` and `Locked`, which are kinds of it. |

## Using it

```cpp
pdm_protocol::ReadSession session(link);
session.connect(serial);
const auto backup = pdm_protocol::Backup::read(session);
pdm_protocol::Programmer(session).program(type, data, backup);
```

## Behaviour worth knowing

{: .warning }
The unit accepts an erase that runs past its configuration into its password
record and its current calibration, which nobody can make again. The erased
range is therefore a constant, and `program` takes a `Backup`, which can only be
made by reading one from the same unit.

The outputs switch off when programming starts and come back when the unit has
restarted. If it is interrupted, the unit stays halted with its outputs off. It
still answers, and can be programmed again.

Any one frame can be lost. Reads are asked again, writes are checked by reading
back, and the restart request is repeated while the unit says it is still
halted.

Reads are confined to RAM, flash and ROM. Reading some of the processor's
registers changes them.

A unit whose configuration has switched CAN transmission off sends no beacon.
`discover` sends an empty frame every half second, which such a unit answers.

A session that is not disconnected times out by itself.

## Tests

| Target | Proves |
| --- | --- |
| `pdm_protocol_test_session` | Against a fake unit: discovery, reads of every length, and units that stall, refuse, or answer out of order. |
| `pdm_protocol_test_programmer` | What is and is not erased, any single frame lost, units that must be left alone, a worn flash cell, an interrupted unit. |
| `pdm32_test_flash` | The same against MoTeC's firmware in the [simulator](../sims/pdm32.html) (slow; needs the firmware image). |
