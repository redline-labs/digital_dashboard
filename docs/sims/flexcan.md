---
title: flexcan
parent: Simulators
nav_order: 18
---

# flexcan

## Overview

FlexCAN2, the CAN controller of the MPC5554 and of other Freescale parts of its
time. It is in `sims/peripherals/flexcan` because more than one SoC carries it.
The [MPC5554](mpc55xx.html) is the first user here.

The model follows the MPC5554 reference manual. Where the manual is silent or
wrong, it follows what a part with this module did on the bench, and the comment
there says "measured".

The controller times the bus on its own side: `common::CanBus` hands frames over
at once. A frame waits for the bus, takes part in arbitration, lasts as long as
its bits and stuff bits do at the programmed rate, and ends valid or with an
error.

## Public headers

| Header | |
| --- | --- |
| `flexcan/flexcan.h` | `FlexCan`: the device, its interrupt lines, counters, faults and observers. |
| `flexcan/variant.h` | `Variant`: what differs between parts (buffers, reset state, which MCR bits exist, which buffers share an interrupt), with `is_sound()` for a `static_assert`; and `Clocks`. |
| `flexcan/registers.h` | The register table and the fields of MCR, CR and ESR. |
| `flexcan/frame.h` | A CAN 2.0 frame, its length on the wire and its arbitration key, all `constexpr`. |

A SoC describes its part once, as a `constexpr Variant`, and connects the lines
from its interrupt table:

```cpp
inline constexpr Variant kFlexCan{.buffers = 64,
                                  .mcr_out_of_reset = 0x5980,
                                  .mcr_bits = Mcr::kBase,
                                  .mcr_fixed = 0x0080,
                                  .groups = kFlexCanGroups};
static_assert(is_sound(kFlexCan));
```

## Behaviour worth knowing

- **Receiving takes time.** A frame reaches its buffer when it is valid, not when
  another node sends it. `receive()` returning true means that the frame is on the
  bus, not that a buffer took it.
- **Who sends decides how frames wait.** `CanNode::sender_queue()` says whether a
  node has a buffer per ID, where a newer frame replaces the one waiting, or a
  queue. The simulators' host sends as an adapter does: a queue, in order. At most
  1,024 frames wait; more are dropped with a warning.
- **Errors have consequences.** The error counters, error passive, bus off and its
  recovery are modelled, for this controller and, more simply, for the other
  transmitters.
- **Out of range is not fatal.** FD frames, error frames and identifiers too wide
  for their format are dropped with one warning. An access outside the registers is
  logged as a model gap.

Not modelled: BUSY codes, overload frames, the wake-up filter, doze mode, and
MCR's refusal of user-mode accesses.

## Faults

`CanBus::set_faults()` gives the wire a fault for a time: cut, shorted, stuck
dominant, disturbed, a node that sends error flags, or only one other node on the
bus. `set_transceiver()` puts the transceiver in standby. The controller itself
can hang in a soft reset, acknowledge a freeze or a disable late or never, and
have stuck bits in its buffers.

A list of faults that makes no sense is refused with `std::invalid_argument`, and
the faults in force stay.

## Tests

| Target | Proves |
| --- | --- |
| `flexcan_test_frame` | Frame lengths and arbitration, at compile time; what a frame from the bus may not be. |
| `flexcan_test_modes` | Registers, reset, freeze, disable, soft reset, TIMER, interrupts, the controller's own faults, snapshots. |
| `flexcan_test_buffers` | Matching, masks, the lock, overrun, remote and own frames, when a request moves out. |
| `flexcan_test_bus` | Bus time, stamps, arbitration, loop back, listen-only, the other transmitters and their queues. |
| `flexcan_test_errors` | Error counters, bus off and recovery under each fault. |
