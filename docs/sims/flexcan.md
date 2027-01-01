---
title: flexcan
parent: Simulators
nav_order: 18
---

# flexcan

## Overview

FlexCAN2, the CAN controller of the MPC5554 and of other Freescale parts of its
time. It is in `sims/peripherals/flexcan` because more than one SoC carries it.
The [MPC5554](mpc55xx.html) and the [SC560002](sc560002-can.html) use it.

The model follows the MPC5554 reference manual. Where the manual is silent or
wrong, it follows what the two modules of an SC560002 did on a bench in November
and December 2026, and the comment there says "measured". The figures are
[below](#what-the-hardware-does).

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
- **MCR out of reset is the variant's, or the board's.** A boot loader that ran
  before the simulated program may have left another value:
  `set_mcr_out_of_reset()` takes it, and refuses one the module cannot have.
- **Random error flags repeat.** Their times come from a seed made of the
  controller's name, or the one given to `seed_error_flags()`.
- **The bus decides who may access it.** The module does not know the mode of the
  program. MCR's SUPV is in `mcr().supervisor_only()` for the SoC's bus to ask.
- **Out of range is not fatal.** FD frames, error frames and identifiers too wide
  for their format are dropped with one warning. An access outside the registers is
  logged as a model gap.

Not modelled: BUSY codes, overload frames, the wake-up filter (WAKSRC) and doze
mode. Setting either of the two bits warns once, and so does a BUSY code written
by a program, which is taken as inactive. The word patterns of a RAM test are not
reported.

## What the hardware does

Everything here was measured unless it says otherwise, at 500 kbit/s and with an
80 MHz system clock: a bit is 2 us or 160 cycles. Both modules of the unit, with
64 and 32 buffers, behaved alike except where both are named.

### Requests, choice and time stamps

| | Measured | Model |
| --- | --- | --- |
| Move out of the buffer, idle bus | within about 70 cycles of the request with 32 buffers, 70 to 125 with 64 | 1.75 system clocks for each buffer in use: 56 and 112 cycles |
| Start of frame, idle bus | not seen on the wire ([open](#open-questions)) | 1.5 bit times after the request |
| Time stamp, idle bus | TIMER at the request plus 3 to 4 bits | TIMER 2 bits after the start of frame |
| Flag after the stamp | 45 bits for an empty frame, 115 to 118 for 8 bytes | 45, 116 to 118 |
| ESR TXRX sets | 1.06 to 1.48 bits after the request | at the start of frame |
| ESR IDLE clears, idle bus | 0.82 to 1.23 bits after TXRX | 1 bit after it |
| The next frame is chosen | 27 bits before the flag of the one on the bus | 2 bits before its CRC field |
| The next frame moves out | a request behind an 8-byte frame could be changed up to 210 us after it was made, and not from 230 us | at the end of the ACK delimiter |
| First frame out of freeze | held back about 11 bit times | 11 bit times from the next bit boundary |

- Without LBUF the lowest identifier goes first, and of equal ones the lower
  buffer. With LBUF the lowest buffer goes first.
- A CODE of 8 written before the move out cancels a request, and a new request
  replaces its data. After it the frame goes out as copied, without a flag or a new
  CODE, and a request made meanwhile is sent after it. Written in about the last
  25 us of a 255 us frame, CODE 8 no longer held back the flag.
- The manual has the time stamp at the start of the identifier field, 1 bit after the
  start of frame.
- A frame that follows another without a gap, and another node's, clears IDLE at
  its start. That is the model's choice.

### Receiving

- A frame is matched against the buffers at the start of its CRC field. A buffer
  armed 25 bits or more before the end of frame took it, and one armed 24 or less
  did not.
- Of several matching buffers the lowest free one takes the frame: an empty one, or a
  full one whose CS was read since its frame. If none is free the highest is
  overwritten, and becomes OVERRUN if it was not read. Clearing the flag frees
  nothing and prevents no overrun.
- MAXMB at or above the number of buffers works as the last buffer: 32, 33, 40 and
  63 on 32 buffers. The manual says that the module then stops.
- Reading CS locks a buffer. Reading TIMER, or the CS of any other buffer, whatever
  its CODE, releases it. The lock does not lapse, and there is one at a time.
- Frames for a locked buffer wait in the serial message buffer and overwrite each other
  there. At the release the last one moves in at once: the first CS read, about 20
  cycles later, shows it. Its stamp is that of the last frame to start on the bus
  while it waited.
- A release in the last 24 bit times of a matching frame holds the move-in until that
  frame is valid: 105.7 to 107.0 bit times after its stamp, where frames moved in
  unheld at 105.1 to 107.5. The frame itself follows 1.04 bit times later; the model
  takes 1.
- CODE never showed BUSY, polled every 13 to 29 cycles through both kinds of move-in.
  CODE 1, 3 and 5 written by a program read back as 0, 2 and 4.
- The module's own frame reaches a matching receive buffer if another node acknowledged
  it, or in loop back, with the transmit buffer's stamp, and 1.7 us before the transmit
  flag. The model has it one bit before. Without an acknowledge nothing is stored.
- A remote frame is answered from a buffer with CODE 0xA: it read 0xE 108 us after the
  request, then 0xA again. The requesting buffer becomes an empty receive
  buffer, and held the answer 332 us after the request.

### Freeze, disable and soft reset

| | Measured, cycles | Model |
| --- | --- | --- |
| Freeze, idle bus | 66 to 210, median 120 | the next bit boundary and 0.2 us |
| Freeze again right after leaving it | 94, every time | 0.875 us after the request, for one bit time after leaving |
| Freeze under a frame | 107 bit times after the frame's stamp, up to 18,012 after the request | the end of the end of frame |
| Leaving freeze | 40 to 42 | at once |
| Soft reset | 41, or 43 with MDIS set | at once |
| Enabling | 40; 57 and 63 in another run | at once |
| Disable, from freeze or on an idle bus | 61 and 65, the first poll | at once |
| Disable under a frame | 65 to 18,049, median about 8,900 | the end of the intermission, 3 bits after a freeze |

These include the polling loop, so for the short ones the hardware's own time is only
bounded. One freeze right after enabling the module took 386 cycles, which was not
seen again. A freeze requested together with enabling is granted at once in the model,
so that no frame starts between them.

A soft reset keeps MDIS and sets FRZ, HALT, NOTRDY, SUPV and the acknowledge of the
mode it ends in. It restarts TIMER from 0 and ends bus off, with BOFFREC set too. The
individual masks read 0 and ignore writes outside freeze, in disable mode as well.

### Errors

- An unacknowledged frame adds 8 to TEC and is sent again every 252 us (8 bytes), to
  TXWRN at 96 and error passive at 128 after 4.0 ms. There TEC stays. The first good
  frame takes it to 127 and back to error active.
- With a transceiver in standby every dominant bit reads back recessive. One request adds
  8 for its start of frame and for each bit of its error flag, and is error passive
  after 33 us. Then each try, every 52 us, adds 8, to bus off 815 us after the request.
  The 32-buffer module took 764 us in a run in which the other took 818. Why is not
  known; the model takes 817 for both.
- Entering bus off, ESR shows error active with TEC 0 and TXWRN for about 2 us (0x4242)
  before it shows bus off (0x0032: FLTCONF 11, where the manual has 1x). REC reads 0 from
  then on.
- While bus off, TXECTR counts the sequences of 11 recessive bits, one in 22 us on an
  idle bus, and TXWRN follows it from 96. Recovery takes 128 of them, 2,816 us.
  With BOFFREC the module stays bus off, and TXECTR reads 0 from the 128th on.
- With an error-flag fault or stuck-dominant time in a sequence the model's count is an
  approximation of at most 10 bits.
- Listen-only mode shows error passive.

### Alone with one other node

`BusFault::Mode::Alone` is the bench's own situation: nobody else acknowledges the
other node's frames, so each fails at its ACK slot unless the module takes it. Measured
with 8-byte frames back to back at 500 kbit/s. The sender goes error passive after 16
failures, about 3.6 ms, and from then on its recessive tail is 27 bits long in place
of 11.

| Module | Receiving | With a request of its own |
| --- | --- | --- |
| 250 kbit/s | nothing for 3.7 ms, then REC + 1 to 2 in 100 us; passive at 11.9 to 12.4 ms, REC stays 128 | TEC + 8 a try from about 4 ms; passive at 4.8 to 5.0 ms, bus off at 9.8 to 10.0 ms |
| 1 Mbit/s | REC + 1 to 2 in 100 us at once; passive at 7.7 to 7.9 ms, REC stays 128 | REC + 36 in 100 us; passive (REC 135) at 0.5 to 0.6 ms; TEC stays 0, with ACK errors |
| 500 kbit/s, standby | REC + 1 a frame for 3.5 ms, then a jump; passive (REC 135, once 128) at 3.8 to 3.9 ms | passive (TEC 136) at 0.2 to 0.4 ms, then + 8 every 400 to 500 us; bus off at 5.3 to 5.4 ms |
| 500 kbit/s | no error | not run |

On the quiet bus the receiving cases count nothing, and a request at 250 kbit/s or
1 Mbit/s reaches error passive by ACK errors, at 8.0 and 2.0 ms, and stays there.

The model applies per frame what the table amounts to, and the simulator it was ported
from was within 0.4 ms of these times. In every other mode the other nodes follow the
module's bit rate and acknowledge each other, and nothing reaches a module whose
transceiver is in standby.

### The wake-up

In disable mode with MCR's bit 0x0040 (later modules' SLFWAK), another node's frame sets
ESR's WAKINT. Running, in freeze, or with WAKMSK alone it does not. WAKMSK gates the
interrupt and not the flag, and the interrupt is raised only once the module is out of
disable mode. The module does not enable itself. Writing 1 clears both. On a
quiet bus nothing was set in 5 ms.

### Open questions

- **Where the start of frame is.** It was not seen on the wire. TXRX and the flag fit a
  start 1.5 bits after the request with the flag at the end of frame, as modelled. They
  also fit a start at 1.3 to 1.7 bits, if TXRX sets at the sample point before it, and
  less well one at 0.3 to 0.7 bits with the flag a bit after the end of frame, which the
  time to bus off suggests. A scope on the TX pin would decide.
- How long after leaving freeze the 94 cycles hold, and whether they follow the bit time.
- When WAKINT sets: at the frame, as modelled, or as the module is enabled again.
- What a CS read or write does while a released frame waits for the end of another. In the
  model a read locks the buffer again and a write drops the frame.
- Whether a receiving buffer that is armed again during a frame still takes it. In the
  model it does.
- What a module in standby counts when the other nodes acknowledge each other.
- One release in 58 showed no move-in within 1 ms. It did not happen again in 120 tries.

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
