---
title: sc560002 serial and ports
parent: Simulators
nav_order: 5.72
---

# sc560002 serial and ports

The SC560002's queued SPI, its serial interface, its general-purpose ports and
its edge port: what the registers do, and what the models in
`sims/soc/sc560002` make of them.

There is no manual for this part. The serial interface and the two kinds of port
follow the MMC2107's (MMC2107 Technical Data, chapters 16, 11 and 12), and their
registers have that manual's names. Nothing at hand describes the queued SPI;
its layout resembles the QSMCM of the MPC565, and where this page names an
MPC565 register for one, the match is a guess unless a measurement is given.
What is called measured was measured on a unit in November and December 2026.

| Module | Base | Interrupt sources | Model |
| --- | --- | --- | --- |
| Queued SPI | 0xDB0000 | not known | `Qspi`, `sc560002/qspi.h` |
| Serial interface | 0xFC0000 | 18, receive | `Sci`, `sc560002/sci.h` |
| Ports A to D | 0xDE0000 | none | `Ports`, `sc560002/ports.h` |
| Edge port | 0xD90000 | 51, 52, 53 for pins 0, 1, 2 | `EdgePort`, `sc560002/edge_port.h` |

All four take a byte, a halfword or a word as the bytes it covers, each in its
register. This was measured on all four for reads, and for writes on the port
latches, the edge port, the serial interface and the queued SPI's delay
registers. Nothing traps but a misaligned access, which the core refuses.

What the pins are wired to is the board's business. It gives the ports and the
edge port the levels of their inputs, attaches a chip to each select of the
queued SPI, and gives the serial interface its line.

## Queued SPI

A queue is up to 32 frames. Each has an entry in three RAMs: the word to send,
the word received, and a command that names the chip select, the width and the
clock.

### Registers

| Offset | Register | |
| --- | --- | --- |
| +0x00 | Module control | Bit 15 runs the module; clearing it stops a queue in progress, whose done bit then never comes (none in 10 ms). Bit 14 reads 1 whatever is written. Programs write 0xC000, which would be MSTR and WOMQ in the MPC565's SPCR0. |
| +0x02 | Baud | The divisor, in the low byte. [Locked](#the-divisor-lock) most of the time. It has been seen to hold 0x0404, the reset value of the MPC565's SPCR1; the model resets it to 0. |
| +0x04 | DSCKL | Bits 6:0, the delay before the clock for entries with command bit 28. Without that bit it changes nothing. |
| +0x06 | DTL | Bits 8:0, the delay after the frame for entries with command bit 29. Without that bit it changes nothing. |
| +0x08 | Queue control | Writing 0x8200 starts the queue. Bit 15 reads 0 at once; bit 9 stays set, so this reads 0x0200 after a transfer. |
| +0x0A | Second queue, control | See [the second queue](#the-second-queue). |
| +0x0C | Queue pointers | Bits 12:8 the first entry, 4:0 the last; the others read 0. |
| +0x0E | Second queue, pointers | As +0x0C. The first queue does not read them. |
| +0x10 | Status | See [the status](#the-status). |
| +0x12 | Second queue, status | Reads 0 after 0x0F00 is written to it. |
| +0x14 | Not known | Programs write 0x80 before each transfer. It does not clear the status. |
| +0x16 | Pin levels | Pins in bits 11:4; perhaps the MPC565's PORTQS. |
| +0x18 | Pin directions | Perhaps DDRQS. |
| +0x1A | Pin output latch | Perhaps PORTQS. |
| +0x1C, +0x1E | Not known | Programs clear them once. |
| +0x400 | Transmit RAM | 32 halfwords. |
| +0x440 | Receive RAM | 32 halfwords. The reply to a frame lands at the index of its entry. |
| +0x480 | Command RAM | 32 words. |

An access to the three RAMs costs one cycle more than one to a register, whether
it reads or writes; the figures are in [mcore timing](mcore-timing.html#memory).

### The command word

| Bits | |
| --- | --- |
| 7:0 | The chip-select pins, inverted: a 0 asserts one. |
| 19:16 | The frame's bits; 0 is 16. |
| 21 | Not known. |
| 22 | No effect seen, alone or with bit 23. |
| 23 | Breaks the frame when set without bit 22 (below). |
| 25:24 | The clock prescaler m. |
| 28 | DSCK: the delay of +0x04 before the clock. |
| 29 | DT: the delay of +0x06 after the frame. |
| 30 | Keeps the select asserted after the frame. |
| 31 | No effect seen. |

The clock is f_sys / (2^(m+1) × divisor). At 80 MHz and divisor 5 that is 8, 4, 2
and 1 MHz for m = 0 to 3. The data is clocked the same way in all four: m is no
choice of polarity or phase.

Bit 30 was measured with a device that decodes what it receives. Clear in every
entry, each frame was a transaction of its own; set in the last entry too, the
select stayed asserted after the queue until the next one started, 1.6 s later.
It is not the MPC565's BITSE, as the width comes from bits 19:16 either way. Bit
31 clear in every entry left a transaction whole. It may still matter for
something that a single queue does not show.

{: .warning }
The model has these two the other way round: bit 31 keeps the select asserted to
the next entry and bit 30 does nothing but log a warning that its function is
unclear. A program that sets both bits in every entry but the last sees no
difference. At the end of a queue the model releases the select whatever bit 31 is.

Bit 23 alone makes the receiver see other bits. With it in all five 8-bit frames
of an EEPROM read, at 2 or 8 MHz, or in the first only, the opcode 0x03 arrived as
0x07; in frames 2 to 5 only, the address arrived as 0x09E, with one clock more
than the frames' 40 bits, and the data came back shifted. The queue took as long
as without it. What it does to the clock or the data line (an extra edge, a
change of phase) is not known and would take a logic analyser. The model ignores
bits 21 to 23 and logs each once.

Whether a board decodes the select pins as a number or uses each as a line of its
own is not known for the one that was measured. The model compares the whole
inverted byte with the mask a chip was attached with.

### Running a queue

Entries run from the first pointer to the last, and go on at entry 0 after entry
31: 0x0102 runs entries 1 and 2, 0x0202 entry 2 alone, 0x1F1F entry 31 alone,
0x1F02 entries 31 and 0 to 2, 0x1E01 entries 30, 31, 0 and 1.

A start is ignored in three cases, and the model logs an error for each:

- The done bit of the last queue is still set. Measured: the status stays as it
  was and so does the receive RAM. A program has to clear it before each start.
- A queue runs. Measured: it goes on to its own end, also if the done bit or the
  queue control was cleared before the second start. A write of the pointers
  while it runs is ignored too, and reads back the old value.
- The module is stopped. This one is assumed.

Writing 0 to the queue control does not stop a queue that runs.

### The divisor lock

The baud register ignores writes while bit 15 of the module control and bit 9 of
the queue control are both set, and while a queue runs. Bit 9 stays set after
every start, so the register is locked between transfers too. Clearing either bit
unlocks it: the module control written as 0 or 0x4000, or the queue control as 0
or as 0x8000, which reads back 0.

A program that sets the divisor has to clear the queue control first. Writing 0
and 0xC000 to the module control and then the divisor is not enough: with the
queue control at 0x0200 the divisor keeps its old value.

### The status

| Bits | |
| --- | --- |
| 15:12 | 0xE while a queue runs; 8 at rest with the module running and bit 9 of the queue control set; otherwise 0. |
| 9 | The queue is done. |
| 8 | A frame has ended; each frame's end sets it again. |
| 4:0 | The last entry whose frame has ended. |

After a queue over entries 0 and 1 it reads 0x8301, over 0 to 7 0x8307, and after
entry 31 0x831F. Programs also clear a bit 11 (with 0x0B00) and a bit 10 of the
second queue's (with 0x0F00). What bit 11 is, is not known.

Writing 1 clears bits 9 and 8, in any state and while a queue runs; writing 0
keeps them, and no write changes bits 4:0. Only the lanes of the register count:
the byte at +0x10 or the high half of a word clears done, the byte at +0x11 or a
word's low half with the same bits does not. Stopping the queue control, turning
the module off and on and writing +0x14 clear neither flag.

### How long a queue takes

| Part | System clocks |
| --- | --- |
| The queue | 8 |
| Each frame | (2 × bits + 1) × 2^m × divisor |
| Between two frames | 10/3 |
| DSCK, in place of the frame's half bit | 4 × DSCKL, where 0 stands for 128 |
| DT, after the frame, the last one too | 32 × DTL − 5, where 0 stands for 512 |

Two 10-bit frames at m = 0 and divisor 5 take 222 clocks, 2.8 µs at 80 MHz; five
8-bit frames at m = 2 take 1,722, 21.5 µs. Selects, chaining and the width cost
nothing beyond this. The delays do not scale with the prescaler or the divisor,
and with both bits set they add.

The rule was fitted to these measurements at 80 MHz, with 8-bit frames at m = 2:

| Divisor | 31 frames, µs | 5 frames, µs |
| --- | --- | --- |
| 2 | 55 | 9 |
| 5 | 134 | 21 |
| 10 | 265 | 43 |
| 20 | 528 | 85 |
| 64 | 1,688 | 272 |

and to these at divisor 5, where the clocks include about 64 for the measuring
routine's own start and poll loop and the queue's 8:

| m | Two 10-bit frames, clocks | Five 8-bit frames, clocks | Five 8-bit frames, µs |
| --- | --- | --- | --- |
| 0 | 272 | 488 | 6.1 |
| 1 | 488 | 928 | 11.6 |
| 2 | 904 | 1,768 | 22.1 |
| 3 | 1,744 | 3,480 | 43.5 |

At 24 MHz, divisor 2 and m = 2, which is a clock of 1.5 MHz, four 8-bit frames
took 23 µs. Divisor 32 would give 94 kHz there.

The queue's 8 clocks come from when the done bit is first seen after a start: for
one 10-bit frame after 80 single-cycle instructions uncached and 90 cached. 5 to 8
clocks fit; 8 was chosen.

The gap between frames measured 2.3 to 4.7 clocks, 4.2 to 4.7 in most cases,
whatever the width, the prescaler, the cache and the CPU's activity (2.9 at
m = 2). The first frame ends no later than the rule has it. 10/3 is within the
polling step of the five-frame reads, and 4 is not.

DSCKL 4, 0x20, 0x40, 0x7F and 0 added 11, 124, 250, 504 and 506 clocks a frame at
m = 0 and divisor 5; 0x7F added 484 and 495 with the longer half bits of m = 2 and
of divisor 10. DTL 1, 2, 4, 0x10, 0x7F, 0x80, 0xFF and 0 added 33, 66, 121, 506,
4,059, 4,092, 8,162 and 16,379.

Divisor 1 gives no usable clock: the select stayed asserted for 1.5 s without one
complete byte. 0 was not tried. The model runs 1 like any other and takes 0 as 1.

In a whole program with the cache and the MPU on, the model's queues are 1.6 to
1.7 clocks a frame too long (23.12 µs for ten 10-bit frames, 22.88 measured), and
those of one and two frames 3.4 to 4.9 % in some cases. Part by part, for each frame
with its four accesses to the RAMs:

| | Measured, cycles | Model, cycles |
| --- | --- | --- |
| The MPU, cached | 8.1 | 6.0 |
| The MPU, uncached | 0 | 0 |
| User mode | 1.0 | 0.8 |
| Code and queue, cached | 146.8 | 150.8 |
| Code and queue, uncached | 176.8 | 173.8 |

User mode costs mostly once for each transfer, by the two traps into and out of
supervisor mode: 134 cycles with a cold cache, 121 in the model.

### The second queue

Writing 0x8200 to +0x0A runs a second queue over the same RAMs, from the pointers
in +0x0E (0x0203 ran entries 2 and 3, 0x1F00 entries 31 and 0), and sets bit 9 of
+0x12. That status read 0x8303 after entries 2 and 3, and 0x8702 and 0x8700 after
0 to 2 and after 31 and 0. What its bit 10 means is not known.

The model does not run it. It keeps +0x0A and +0x0E, warns about a write of
+0x0A that is not 0, and reads +0x12 as 0.

### The model

A chip is a `SpiSlave` (`sc560002/spi_chip.h`), attached with the mask of the
selects that address it. Its `begin()`, `xfer()` and `end()` are one transaction:
the frames sent while its select stays asserted. All frames of a queue are
exchanged at the moment it starts, and the receive RAM has the replies at once;
only the status follows the time on the wire. A chip that needs the real end of
its transaction, as an EEPROM does for its write cycle, is told it beforehand by
`select_rises_at()`.

A chip that must see what the program does between two frames of a queue is
attached with `SelectRelease::WhenDoneIsRead`. If such a chip has the first frame
of a queue of two or more, its select is released by the second read of the status
after the first frame's end. The done bit does not show before that read, nor
before the queue's time is over. If nobody reads the status, the select stays
asserted until the next start or a reset. This is a means of the model, not
something the part does.

A frame to a select without a chip gets all ones and a warning, once for each
mask. `set_tap()` changes a chip's replies on their way to the receive RAM, for
faults; `on_transaction` and `frames` are for watching. `frames` is not part of a
snapshot.

No interrupt is modelled: whether the module has one is not known. +0x16 to +0x1A
are storage and move no pins. The other registers below the RAMs whose function
is not known are storage too and warn once, except for the values in the table
above that programs write to them.

## Serial interface

An HC12-style UART.

| Offset | Register | |
| --- | --- | --- |
| +0, +1 | SCIBDH, SCIBDL | Bits 12:0 the divisor SBR; resets to 4. |
| +2 | SCICR1 | 7 LOOPS, 6 WOMS, 5 RSRC, 4 M (9 data bits), 3 WAKE, 2 ILT, 1 PE, 0 PT (odd). |
| +3 | SCICR2 | 7 TIE, 6 TCIE, 5 RIE, 4 ILIE, 3 TE, 2 RE, 1 RWU, 0 SBK. |
| +4 | SCISR1 | 7 TDRE, 6 TC, 5 RDRF, 4 IDLE, 3 OR, 2 NF, 1 FE, 0 PF; resets to 0xC0. |
| +5 | SCISR2 | 0 RAF. |
| +6, +7 | SCIDRH, SCIDRL | 7 R8 and 6 T8, and the low eight bits. |
| +8 | SCIPURD | On the MMC2107, pull-ups and reduced drive. |
| +9 | SCIPORT | Bit 0 reads the RXD pin. |
| +0xA | | Eight bits of storage. |
| +0xB to +0xF | | Not known. |

+0xA is where the MMC2107 has SCIDDR, of two bits. Here 0xFF, 0x7F, 0x55, 0xAA and
0 all read back as written, so it is another register. The block from +0 to +0xB
once read 00 04 00 00 C0 00 00 00 00 03 00 00.

A bit takes 16 × SBR system clocks; SBR 0 stops both directions. The model logs
the rate when the divisor or the clock changes, as in `sci: SBR 1024: 4883 baud at
f_sys 80.000 MHz`. A character on its way keeps the bit time it started with.

### Sending and receiving

A flag is cleared by reading SCISR1 with it set and then accessing SCIDRL: a write
for TDRE and TC, a read for the others. Setting TE sends an idle character first.

The line is a `common::KLine`, the wired-AND of this transmitter and a tester at
the other end. The transceiver puts the line back on RXD, so the interface
receives every character it sends. The receiver looks for a falling edge, takes
each bit as the majority of samples 8, 9 and 10 of 16, sets NF when they
disagree, and is finished at sample 9 of the stop bit. A wrong rate therefore
gives framing errors and wrong bytes, and two senders at once give a mixture.

While RDRF is set, a further character is lost: OR is set and SCIDRL keeps the old
byte. Measured with 0xA5 as the first of two. A framing error comes with RDRF, so
it holds up reception in the same way.

IDLE comes after a character's time of ones, once for each time the line goes
quiet. With ILT set the count starts at the stop bit, with ILT clear after the
last 0 of the character, so that the ones at its end count. RAF is set from the
start bit to IDLE.

Measured at 10,395 baud (SBR 481, a bit of 96.2 µs) with the interface's own echo:

| | Unit | Model |
| --- | --- | --- |
| RAF, after the write of SCIDRL | 48 µs | at the start bit |
| TDRE clear after the write | 5 to 90 µs | not at all if the transmitter is idle |
| RDRF, after the write | 1.06 characters | as the line has it |
| TC | together with RDRF | 42 µs after RDRF, at the end of the stop bit |
| IDLE after RDRF, ILT clear | 0.8 character | 0.80 |
| IDLE after RDRF, ILT set | 1.0 character | 1.00 |

The model starts a character at the write, where the unit waits. The transceiver's
delay was not measured and may be why RDRF and TC come together.

### Interrupts

Source 18 is raised while RIE is set with RDRF or OR. The sources for TIE, TCIE
and ILIE are not known. The model raises nothing for them and warns once for each.

### Sleep, break and loop modes

RWU puts the receiver to sleep: characters set no flag, and neither does an idle
line.

- With WAKE clear an idle character on the line clears RWU and sets no flag. On a
  line that has been idle that long already, RWU clears by itself 82 to 85 µs after
  it is set, less than a bit, with ILT 0 and 1 alike. The model takes 0.875 of a
  bit.
- With WAKE set a character whose top data bit is 1 wakes it and is received; RWU
  clears as RDRF is set. Measured with 8 bits: 0x12 leaves it asleep, with RAF set
  during the character, and 0x92 wakes it.

SBK sends breaks for as long as it is set with TE, 10 or 11 bits of 0, before any
queued data, and then at least one 1. A received break is data 0 with FE and RDRF.
This and the loop modes follow the manual and were not measured.

With LOOPS the receiver hears the transmitter and not the line; with RSRC it
hears the TXD pin, which carries the same. On the MMC2107 a bit of SCIDDR decides
whether the transmitter still drives the pin. This part has no such bit, and what
it does is not known. The model drives the line as in normal mode and logs an
error.

WOMS changes only the electrical drive and is not modelled; nor is what doze mode
does. +8, the writes of +9, and +0xB to +0xF are storage and warn, since on the
MMC2107 they control the pins. The line remembers a quarter of a second, more
than the longest character takes.

## Ports A to D

Each port has eight pins and four registers, with n from 0 for port A:

| Offset | Register | |
| --- | --- | --- |
| +n | PORTx | The output latch. |
| +0x0C + n | DDRx | 1 makes a pin an output. |
| +0x18 + n | PORTxP, SETx | Reads the pins. A write sets the latch bits that are 1 in it. |
| +0x24 + n | CLRx | A write clears the latch bits that are 0 in it. |

An output reads its pin, not its latch (section 11.4.2.3 of the manual), so a
program sees a short on a pin that it drives.

The board gives the constructor the levels of the inputs and changes them with
`set_input()`. `on_pins` tells it when a register write or a reset has changed the
pins of a port, with the levels before and after. A reset clears the latches and
directions, and an output that was high then falls unless its input level is high;
the board's levels stay.

The fault point `in[0]` to `in[3]`, effect `stuck`, holds pins of a port at a
level. An input then reads it, an output reads it back, and the board sees it
too. `on_pins` compares the pins before and after a write, so a short that comes
or goes between two writes is not reported as an edge.

The rest of the page is storage, and warns once for each offset.

## Edge port

The part has three pins where the MMC2107 has eight. Each is an input or an
output, and can request an interrupt.

| Offset | Register | |
| --- | --- | --- |
| +0 | EPPAR, 16 bits | Two bits for each pin, pin n at 2n+1:2n: 00 low level, 01 rising edge, 10 falling, 11 both. |
| +2 | EPDDR | 1 makes a pin an output. |
| +3 | EPIER | The interrupt enables. |
| +4 | EPDR | The output latch. |
| +5 | EPPDR | The pins; a write does nothing. |
| +6 | EPFR | The edge flags; writing 1 clears one. |
| +7 | Reserved | Reads 0; the model reports an access as one beyond the registers. |

EPPAR keeps bits 5:0 and the others bits 2:0, at every width; the bits of pins 3 to
7 read 0. +0 to +3 are for supervisor mode only.

The selected edge sets a pin's flag, on an output as on an input. A pin set to
the low level leaves its flag alone. A pin whose enable is set requests its
interrupt while its flag is set or, set to the low level, while it is low.
Measured on outputs: pins 0, 1 and 2 request sources 51, 52 and 53, each alone, by
level without a change of the pin, and by flag after an edge. The MMC2107 would
have them at 32 and up.

A reset clears everything. That EPDR resets to 0 is chosen: its reset value
could not be observed. An edge that the reset itself makes on a pin sets no flag.

The board gives the levels of the pins as inputs, in the constructor and with
`set_input()`.

## Checks

The unit tests are `sc560002_test_qspi`, `sc560002_test_sci` and
`sc560002_test_ports`. Besides them the four models were run against the ones they
were ported from, through 48,000 random scripts of 2,000 operations each, without
a difference: register accesses of every size, traffic in both directions, line and
pin faults, clock changes, resets and snapshots. The port itself has not been
compared with a unit.
