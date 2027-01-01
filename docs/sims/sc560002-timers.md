---
title: sc560002 interrupts and timers
parent: Simulators
nav_order: 5.71
---

# sc560002 interrupts and timers

## Overview

The interrupt controller of the SC560002 and its two timer modules: what the
hardware does as far as it is known, and what the models make of it. No manual
of the part is public. The controller is the one of the MMC2107 (its reference
manual, chapter 7) with 60 sources where that has 40. The timers are close to the
MIOS14 of the MPC565 (its reference manual, chapter 17). Where a unit on a bench
was asked, its answer is called measured here and overrides both manuals.

When an interrupt reaches the core, and what its entry does, is in
[mcore hardware notes](mcore-core.html).

| Header | |
| --- | --- |
| `sc560002/intc.h` | `Intc`, the controller at 0xE10000; `Icr`, its control register. |
| `sc560002/mios.h` | `Mios`, a timer module: 0xD80000 (`MiosUnit::D8`) or 0xF80000 (`MiosUnit::F8`); `kMiosSources`, the interrupt source of each flag. |
| `sc560002/mios_counter.h` | `ModulusCounter`, either counter of a module. |
| `sc560002/pwm_compare.h` | `PwmCompare`, the 16-bit compare with an output. |
| `sc560002/edge_train.h` | `EdgeTrain`, a tone wheel's edges at a capture input. |
| `sc560002/lanes.h` | What an access to part of a register reads and changes. |

The library is `sc560002_timers`. Its devices are added to a
`mcore::Machine` with the `placement()` of their class:

```cpp
auto intc = std::make_shared<Intc>();
machine.add(intc, Intc::placement(map::kIntc));
machine.set_interrupt_controller(intc.get());
auto timer = std::make_shared<Mios>("miosD8", MiosUnit::D8);
machine.add(timer, Mios::placement(map::kMiosD8));
timer->connect_irq(*intc);
```

## Interrupt controller

Each of the 60 sources has a level from 0 to 31 in a byte of its own. A source
requests while its device's line is high or its bit in IFRH or IFRL is set by the
program. NIER and FIER have a bit for each level, and enable the requests of that
level as normal or as fast ones.

A higher level wins over a lower one, and any fast request over every normal one.
A level that both registers enable is fast.

### Registers

| Offset | Register | Bytes | |
| --- | --- | --- | --- |
| 0x00 | ICR | 2 | Control, below. 0x8000 after a reset. |
| 0x02 | ISR | 2 | Read-only: bit 9 a normal request, bit 8 a fast one, bits 6:0 its vector. 0 without a request. |
| 0x04 | IFRH | 4 | Forces the sources 32 to 59, in bits 27:0. |
| 0x08 | IFRL | 4 | Forces the sources 0 to 31. |
| 0x0C | IPR | 4 | Read-only: the levels with a request, enabled or not. |
| 0x10 | NIER | 4 | The levels that request a normal interrupt. |
| 0x14 | NIPND | 4 | Read-only: IPR and NIER. |
| 0x18 | FIER | 4 | The levels that request a fast interrupt. |
| 0x1C | FIPND | 4 | Read-only: IPR and FIER. |
| 0x40 to 0x7B | PLSR0 to PLSR59 | 1 each | The level of each source, in bits 4:0. Supervisor only. |

| ICR bit | | |
| --- | --- | --- |
| 15 | AE | Autovectored. |
| 14 | FVE | Fast requests have vectors of their own. |
| 13 | ME | Enables the mask. |
| 12 | MFI | The mask is for the fast requests. |
| 4:0 | MASK | The highest level that is masked; the levels below it are too. |

With ME set and MFI clear, the mask holds back normal requests only. With both
set it holds back the fast requests up to its level, and every normal one
whatever its level. MFI without ME does nothing.

| | Normal request | Fast request |
| --- | --- | --- |
| AE set | vector 10 | vector 11 |
| AE clear, FVE clear | 32 + level | 32 + level |
| AE clear, FVE set | 32 + level | 64 + level |

The bits of IPR are levels, not sources. To find out which source a device has,
a program gives the sources distinct levels and reads IPR, with the interrupts
masked. This needs neither NIER nor FIER (measured, November 2026).

An access to part of a register changes that part: NIER merges a byte or a
halfword (measured), and the level bytes read as consecutive bytes at every width
(measured, November 2026). A misaligned load traps with vector 1, as everywhere.

The levels are for supervisors only (MMC2107 reference manual, table 7-1). A
user's access there has no effect and ends in an access error. Users reach the
other registers.

Between the registers (0x20 to 0x3F) and from 0x7C on there is nothing. The model
reads 0 there, drops writes and logs a bad access.

### Sources

| Source | Raised by | |
| --- | --- | --- |
| 0, 1, 2, 3 | The FlexCAN at 0xFA0000: bus off, error, wake-up, message buffers | measured, November 2026 |
| 8, 9, 10, 11 | The FlexCAN at 0xDD0000: the same | 8, 9 and 11 measured, 10 by the order |
| 18 | The SCI | |
| 19 | No device known; of use to software through IFRL | |
| 25 to 35 | The timer at 0xF80000 | [below](#flags-and-interrupt-sources) |
| 40 to 50 | The timer at 0xD80000 | |
| 51, 52, 53 | The edge port's pins 0, 1, 2 | measured, November 2026 |

What the others belong to is not known. The clock synthesizer raises no request at
any level, with its interrupts for a lost lock and a lost clock both enabled
(measured, November 2026).

### When a store reaches the core

The registers hold a store's value at once, but the core sees each store some
cycles later: 2, or 6 where cached code runs ahead of its stores. They arrive
one by one, so a request that is forced right before the store that masks it is
taken after that store. Four things differ from that:

- A read of the controller waits for the stores before it. The core has seen them
  all when it completes.
- A forced request that the program takes back is gone at once, also from the
  stores still on their way.
- A device's line reaches the core at once.
- A store from byte 10 of its cache line on, by code that runs ahead, waits for
  the fetch of the next line if the cache does not hold that.

Which code runs ahead, and the rules for `idly4` and for the instructions that
enable interrupts, are in
[mcore hardware notes](mcore-core.html#when-a-request-reaches-the-core).

`Intc` keeps the stores on their way in a queue, with the settings that the core
will see after each. `next_event()` is the next one that changes the request. The
queue holds 8; of more stores within the delay the oldest arrives early.

### Masking a request that is on its way

Measured on 2026-12-16, and with the protection unit on by 2026-12-24. A fast
interrupt of level 5 was forced in IFRL, and the mask was a store of 0x301D to
ICR. The figure is the number of instructions that ran between the trigger and
the interrupt: the trigger is the instruction that enables interrupts where the
request was held, and the store of the mask elsewhere. Negative is before the
trigger. Every run of a case gave the same.

| Sequence | The core waits, or code is uncached | Code runs ahead |
| --- | --- | --- |
| request held by FE clear; `psrset fe` | 1 | 2 |
| held; mask; 0 to 2 `addi`; `psrset fe` | not taken | 1 |
| held; mask; 3 or 4 `addi`; `psrset fe` | not taken | not taken |
| force; mask | 0 | 4 |
| force; `idly4`; mask; ICR read | not taken | not taken |
| force; `idly4`; mask | not taken | 3 |
| force; 0 to 3 `addi`; `idly4`; mask; ICR read | not taken, -3 to -5 | not taken |
| force; 4 `addi`; `idly4`; mask; ICR read | -6 | -3 |
| force; 0 to 3 `addi`; `idly4`; mask | not taken, -2 to -4 | 3 |
| force; 4 `addi`; `idly4`; mask | -5 | -2 |
| force; 0 to 4 `addi`; mask | 0, -1 to -4 | 2, 1, 0, 0, -1 |
| held; `rfi`, `rte` or `mtcr psr` enables it | 1 | 2 |
| held; `rfi` or `rte` to the mask, or to one `addi` and the mask | 1 | 1 |
| held; `rte` to two `addi` and the mask | 1 | 2 |
| force; `rte` at once to the mask | 1 | 1 |
| held; `rte` to `idly4`; mask; ICR read | not taken | not taken |

A mask store alone therefore does not keep out a request that was raised right
before it: a critical section can be entered with an interrupt inside. An `idly4`
before the store does, where the core waits for its stores. Where code runs ahead,
only a read of ICR after the store does.

With the core waiting for its stores, no request got inside a critical section
that begins with `idly4`, `bseti` and the store in 456 sequences, nor in 1,050
with `idly4` and the store. With a `mov` for the `idly4` it got inside at one
position, right before the section. With permission bit 6 of the protection unit
clear on the controller's page it got inside in 9 of 20 sequences, and with the
bit clear on two other peripheral pages in none of 20. With the unit off it got
inside in 30 of 66 from cache lines that were already read, and in 10 of 66 from
lines that were not.

In a running program with a timer's interrupts at every phase, 68,906 of them
came without one inside a section that begins with `idly4`. With a `mov` in its
place 284 of 36,224 did.

{: .warning }
The simulator does not have every one of these where code runs ahead. In the
simulator this model was ported from, the sequences of the table came within one
instruction of the unit, and within three with the protection unit on and bit 6
clear. The same three-instruction lock came out right in all 66 places from lines
that were already read, in 64 of 66 from cold ones, and in 199 of 224 with the
forcing store at each even byte of its line, from cold ones.

What decides the cold cases is open. The model's fetch waits as a line is entered,
the unit's where the bus is busy, so within a cold line they differ by some
cycles. Over 780 timed runs the model was 2.2 cycles long on average from cold
lines (6 short to 9 long), and within 1 from warm ones. Details that were seen on
the unit and are not modelled:

- With the forcing store at byte 10 of a cold line and 2 or 3 `addi` before the
  lock, the request is taken before the lock.
- A lock followed by `lrw` and a store keeps the request out in 5 cases that the
  model has it in, all with the `lrw` at byte 6 or 8 of its line. The `lrw`
  alone, the store alone, or an `addi` on the `lrw`'s register lets it in; a
  store through another register keeps it out. The `lrw` takes about a cycle
  there as elsewhere, so a wait in it is not the reason.
- With a load from the RAM after the lock, two more cases differ: the store at
  byte 0 of a cold line without an `addi`, and at byte 14 of a warm one with 3.
- Charging the next line's fill its whole wait after a peripheral store in a line
  entered by a jump, and letting a store wait from byte 12 on, not 10, puts the
  byte 10 cases right. It makes the 35 timed runs that it changes worse, from 2.1
  to 3.7 cycles off, so the model does not have it.

## Timer modules

A module has submodules, whose number is their offset divided by 8. A submodule
that is wider than the MPC565's keeps the number of its first 8 bytes. The
submodule's number is also the number of its flag.

| Submodule | Offset | |
| --- | --- | --- |
| 0 (MMCSM0) | 0x000 | The 24-bit counter. The MPC565 has 16 bits there. |
| 4, 8, 12 (MDASM) | 0x020, 0x040, 0x060 | The A units of three pairs of captures. |
| 16, 18, 20 (MDASM) | 0x080, 0x090, 0x0A0 | Their B units: the pairs are 4 and 16, 8 and 18, 12 and 20. |
| 24 (MDASM) | 0x0C0 | A capture on its own, with its SCR at +6. |
| 32, 34, 36, 38 (MDASM) | 0x100, 0x110, 0x120, 0x130 | Compares with the 24-bit counter, each with its SCR at +6. |
| 44 (MMCSM44) | 0x160 | The 16-bit counter. |
| 46 (MDASM46) | 0x170 | A compare with the 16-bit counter, with an output. |
| | 0x206 | MCR, the module's configuration. |
| | 0x216 | The prescaler of both counters (MCPSM). |
| | 0x220 | A unit that the MPC565 does not have, [below](#the-unit-at-0x220). |
| | 0x300, 0x340, 0x380 | The flags of the submodules 0 to 15, 16 to 31 and 32 to 47 (MIRSM). The MPC565 does not have the third group. |

### Registers

| Offset | Register | |
| --- | --- | --- |
| 0x000 | MMCSM0 CNT | The count, in bits 23:0 of a word. |
| 0x00E | MMCSM0 SCR | A halfword, fields below. |
| 0x020, 0x040, 0x060 | MDASM4, 8, 12 data | The count at the edge, a word. |
| 0x02E, 0x04E, 0x06E | MDASM4, 8, 12 SCR | |
| 0x080, 0x090, 0x0A0 | MDASM16, 18, 20 data | The count at the edge, a word. |
| 0x088, 0x098, 0x0A8 | Second data word of the same | What it is for is not known. |
| 0x08E, 0x09E, 0x0AE | MDASM16, 18, 20 SCR | Its low bits are the pair's mode. |
| 0x0C0, 0x0C6 | MDASM24 data, SCR | |
| 0x100, 0x110 | MDASM32, 34 data | The count to compare with, 24 bits of a word. |
| 0x106, 0x116 | MDASM32, 34 SCR | |
| 0x120, 0x130, 0x126, 0x136 | MDASM36, 38 data and SCR | |
| 0x160 | MMCSM44 CNT | The count, a halfword. |
| 0x162 | MMCSM44 ML | Its modulus latch. |
| 0x164 | MMCSM44 SCRD | The SCR once more. |
| 0x166 | MMCSM44 SCR | |
| 0x170, 0x172 | MDASM46 AR, BR | The compare registers A and B, halfwords. |
| 0x174, 0x176 | MDASM46 SCRD, SCR | The same register twice. |
| 0x206 | MCR | |
| 0x216 | MCPSM SCR | |
| 0x220, 0x224, 0x228, 0x22E | The unit at 0x220 | |
| 0x300, 0x340, 0x380 | MIRSM SR0 to SR2 | The flags. A 1 written clears one. |
| +4 | ER0 to ER2 | The flags that request an interrupt. |
| +6 | RPR0 to RPR2 | Read-only: SR and ER. |

| Register | Bits |
| --- | --- |
| MCR | STOP 15, FRZ 13, RST 12, SUPV 7 |
| MCPSM SCR | PREN 15, FREN 14, PSL 3:0 |
| MMCSM SCR | PINC 15, PINL 14, FREN 13, EDGN 12, EDGP 11, CLS 10:9, CP 7:0 |
| MDASM SCR | PIN 15, WOR 14, FREN 13, EDPOL 11, FORCA 10, FORCB 9, BSL 6:5, MODE 3:0 |
| MDASM16, 18, 20 SCR | also a second bit of the edge select, 12 |

The flags are cleared by writing 1. In the MPC565 that is a 0, after a read of
the 1.

### Accesses of other widths

A word access to two halfword registers is the two halfword accesses, the one at
the lower address first. None of them traps (measured, 2026-11-29). The flags
follow from that: a word written at SR clears with its high half, and its low half
goes to a halfword that is no register. A byte clears only what it covers.

There is one exception. A word written at MMCSM44's CNT leaves the high half in
ML too, as a write of CNT alone does; the low half never shows. Two halfword
stores, CNT and then ML, leave ML as written.

The model reads 0 from 0x400 on, drops writes there and logs a bad access. It
takes a misaligned halfword, which the core makes only with MM set in its PSR, as
two bytes. That was not measured.

### When the counters run

After a reset both counters stand. A counter runs while PREN is set and its CLS is
3, the prescaler. Over 10,000 ticks the 24-bit counter of one module advanced
10,016 to 10,020 counts by the other's time so, and none with PREN clear or with
CLS 0, 1 or 2 (measured, 2026-11-11). CLS 1 and 2 are the clock pin, and nothing
drove one.

A counter that is stopped keeps its count and goes on from there. Writing both
bytes of the MCPSM's SCR 0 stops both, so code that waits for a timer after that
never ends (measured).

MCR.STOP stops the submodules whose FREN is set: the prescaler and with it both
counters, a counter, a compare, or a capture, which misses its edges. MCR.FRZ does
the same while the chip is in debug mode. The simulator has no debug mode.

MCR.RST resets the submodules and reads 0. The model clears the control registers
and the flags, and keeps MCR, the counts, the latches and both CP. So does a
reset of the chip, which also clears MCR. The manual leaves the counts and the
latches undefined after that.

### What they count

A counter counts once in PSL x (0x100 - CP) system clocks, which is the core's
clock. PSL divides by its value from 1 to 15, and by 16 for 0. No value stops the
clock; in the MPC565 a PSL of 1 does.

| PSL | Counted over 40,000 cycles (2026-11-11) | Divide |
| --- | --- | --- |
| 1 | 40,024 | 1.000 |
| 2 | 20,012 | 1.999 |
| 3 | 13,341 | 2.999 |
| 4 | 10,006 | 3.998 |
| 15 | 2,668 | 14.996 |
| 0 | 2,501 | 15.994 |

The counts include the cycles of the reads. At 80 MHz a CP of 0xB0 with PSL 1
counts microseconds. With CP 0xFF the 24-bit counter ran at 80.003 MHz over 19
pairs of reads (79.83 to 80.25): one count a cycle, and not half of that, which is
the MPC565's limit (2026-11-10).

A new PSL keeps each counter's count and its place in it, in clocks, or at the
last clock of the new one if that is shorter. A new CP starts a new count, also
one that is the same. A change of the core's clock keeps the place as well. None of
the three was measured.

### Overflow and the modulus latch

A counter counts to its top, 0xFF'FFFF or 0xFFFF. The next count loads the modulus
latch and sets the counter's flag, 0 or 44.

A write of the count goes into the latch too. So a counter to which 0xFFF0 has
been written counts from 0xFFF0 to 0xFFFF again and again, whatever was in the
latch before. A write of ML alone counts from the next overflow on. All of this
was measured on MMCSM44 (November 2026), with 0x8000 and 0x1234 in ML.

MMCSM0 has no register for its latch, but has the latch. After 0x12345678 had been
written to its count it read 0x345678 and more, and wrapped twice from 0xFF'FFFF
to 0x345678, 16.015 s apart; at 80 MHz / 96 that period is 16.017 s, and from 0
it would be 20.13 s. It keeps the latch until the count is written again. The 24
bits were seen in 28 reads over 40 s as well, none of which was over 0x00C0'3ECE
(2026-11-10).

### Compares with the 24-bit counter

MDASM32 and MDASM34 set their flags whenever the count becomes their value. They
need not be written again, and they compare in mode 0 as well, which in the MPC565
is off. The model compares whatever the mode.

They keep 24 bits: 0x015F0B9D reads back 0x005F0B9D. So a program can write the
count plus an interval without masking it. On the unit each flag came twice in 1.5
turns of the counter, 12 counts past the value and again 2^24 counts later, and
writing the same value again after the first changed nothing (2026-11-23).

FORCA and FORCB of their SCR read 0 (measured: 0x2002 where bit 10 had been
written as well). PIN read 1 on MDASM34 of 0xF80000 in mode 0; the model has no
pins for these units and keeps the bit as it is written.

MDASM36 and 38 are laid out the same. The model only stores their registers, so
they set no flag. The SCRs of all four may drive pins, which is assumed and not
known.

{: .note }
MDASM34's flag was once found set on the unit though nothing had armed it in that
run. The model does not have that.

### The compare with the 16-bit counter

MDASM46 compares once. A write of AR arms it if the mode is 4, 5 or 7, and the
first match disarms it. An AR written in mode 0 arms nothing, also when the mode
is set afterwards, and a mode outside those three disarms it.

On the unit one flag came over five turns of the counter for each write
(2026-11-17). A value equal to the count matches a whole turn later: no flag in
the first half turn, and one 65,536 counts after the write, seen 28 counts past AR
(2026-11-19; the model 27).

| Mode | A match | |
| --- | --- | --- |
| 4 (OCB) | sets the output flip-flop, and no flag | No flag measured. The flip-flop is the manual's: it was set already on the unit. |
| 5 (OCAB) | sets the flip-flop and flag 46 | measured: SCR 0xA005 |
| 7 | sets flag 47 and leaves the flip-flop | measured: SCR 0x2007. The MPC565 reserves this mode. |

The flag follows the mode, not the number of the unit. In modes 4 and 5 a match
with the B register would end the pulse, and in mode 4 set the flag. The model
does not compare with B, and only stores it.

In the output modes, 4 and up, FORCA sets the flip-flop and FORCB clears it, or
both together clear it. They read 0, and so do the reserved bits 12, 8, 7 and 4.
PIN reads the flip-flop. The pin itself is inverted by EDPOL unless WOR makes it
an open drain. The flip-flop keeps its level through mode 0, in which the unit
does not drive the pin; `pwm_pin()` is low then. Where the pin leads on a board is
up to the board.

### Captures

An edge latches the 24-bit count. Bits 2:0 of the B unit's SCR are the mode of the
pair, which is not the MPC565's encoding: that reserves 6 and 7.

| B's mode | An edge |
| --- | --- |
| 0 | does nothing |
| 7 | latches the count in B's data and sets B's flag |
| 6 | is for the A unit, which goes by its own mode |
| others | not modelled: a warning, and nothing is captured |

| A's mode | An edge, with B in mode 6 |
| --- | --- |
| 0 | does nothing |
| 2 (IPM, a period) | latches the count in A's data, and sets A's flag from the second edge on |
| 3 (IC) | latches the count and sets A's flag |
| others | not modelled: a warning, and nothing is captured |

A change of either mode starts again with a first edge.

{: .warning }
None of the capture modes was measured, nor any capture's flag. They are what
software for this part programs, read with the manual. It sets bit 2 in every mode
that runs, and whether that bit is part of the mode is not known: the choice
between the pair and a single capture may be in bits 1:0 alone, with 3 for the
pair.

Bits 12:11 select the edge, where the MPC565 has only bit 11. How many edges of a
tooth each of the four values takes is open. The model takes the edges that it is
given to be the ones that are selected. Bit 12 set in mode 7 is reported once as a
model gap.

MDASM24 has its own capture enable in bits 1:0. Bit 3 of its SCR reads back as
written. With it set or clear the unit set no flag within 1 ms, raised no request
and kept its data (2026-11-23), so if it is the MPC565's mode 8, an output, only
the pin would show it. MDASM12, 20 and 24 have no input in the model.

### Flags and interrupt sources

| Flag | 16 | 18 | 20 | 24 | 32 | 34 | 36 | 38 | 44 | 46 | 47 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 0xF80000 | 25 | 26 | 27 | 28 | 29 | 30 | 31 | 32 | 33 | 34 | 35 |
| 0xD80000 | 40 | 41 | 42 | 43 | 44 | 45 | 46 | 47 | 48 | 49 | 50 |

Sources 29, 30, 33, 34, 35, 44, 45 and 48 were measured in November 2026. The
others are assumed from their order. The flags of the first group, such as the
24-bit counter's and the A captures', have no source that is known.

The model sets the flags 0, 4, 8, 16, 18, 32, 34, 44, 46 and 47.

### The unit at 0x220

It has control words and nothing that counts. 0x220 has the bits 24, 12, 8 and 4
in use, 0x224 the bits 14 and 2, and the halfword 0x22E bit 0. Software sets and
clears the ones of a word together. 0x228 reads 1 after a reset, and can be
written. With the bits set none of the four words changed over 100 samples 1,000
cycles apart, and clearing them did not change the rate of the 24-bit counter
(2026-11-23). What the bits control is not known. The model stores them.

Whether MCR.RST sets 0x228 to 1 again was not measured. In the model it then
reads 0.

## Driving the captures

The edges come from outside the chip, and the board or the plant gives them.
`Mios::set_edge_period(pair, period, at)` sets the time between two edges of pair
0 (MDASM4 and 16) or 1 (MDASM8 and 18) from the time `at` on, in ticks, and 0
stops them. A reset of the chip does not change them.

The wheel keeps its place between two teeth. What it had turned of a pitch at
`at` stays turned, also while it stands, and the rest takes the new period. An
interval over several changes is thus the pitch over the wheel's speed along it.

`at` can be before the time that the module has reached, when an access of the
program has taken it past the step of the plant. An edge that falls between the
two is taken at once with the count of its own time, also if the program has
written the counter since. Only its flag is late, by at most that instruction. An
edge that the old period gave after `at` stays, since the program may have read
it, and the new period counts from it.

`set_edge_pattern()` gives the wheel uneven teeth: a factor for each interval of
a revolution, 65536 for an even one. It is not in a snapshot, which has the rest.

## What is not modelled

Each of these is logged once as a model gap when a program gets there, for the
first module that it happens in.

| | |
| --- | --- |
| CLS 1 or 2, EDGN, EDGP | The clock pin and the load pin. Nothing drives them, and a counter on its pin stands. |
| MCR.SUPV | It is stored, and users are not refused. |
| BSL of a capture or of MDASM46 | Another counter bus. The unit keeps its usual counter. |
| Modes of MDASM46 other than 0, 4, 5 and 7 | Nothing is compared. |
| Capture modes other than the above, bit 12 of the edge select | See [Captures](#captures). |
| MDASM12, 20, 24 set to capture, unknown bits of MDASM24's SCR | They have no input. |
| A register that is only stored, when it changes | Among them MDASM46's BR, the SCRs of the 24-bit compares, whose FREN does work, MDASM36 and 38, and the unit at 0x220. |

PIN of the units other than MDASM46, and PINC and PINL of the counters, are
storage too, without a report.

## Registers by name

`registers()` gives a debugger the controller's registers as `ICR`, `ISR`, `IFRH`,
`IFRL`, `IPR`, `NIER`, `NIPND`, `FIER`, `FIPND` and `PLSR[0]` to `PLSR[59]`, and a
timer's as these:

| Name | Offset | Bytes |
| --- | --- | --- |
| `MMCSM0_CNT` | 0x000 | 4 |
| `MMCSM0_SCR_HI`, `MMCSM0_SCR_LO` | 0x00E, 0x00F | 1 |
| `MDASM4_DATA`, `MDASM8_DATA` | 0x020, 0x040 | 4 |
| `MDASM4_SCR`, `MDASM8_SCR` | 0x02E, 0x04E | 2 |
| `MDASM16_DATA`, `MDASM18_DATA` | 0x080, 0x090 | 4 |
| `MDASM16_SCR`, `MDASM18_SCR` | 0x08E, 0x09E | 2 |
| `MDASM32_DATA`, `MDASM34_DATA` | 0x100, 0x110 | 4 |
| `MMCSM44_CNT`, `MMCSM44_ML` | 0x160, 0x162 | 2 |
| `MMCSM44_SCR_HI`, `MMCSM44_SCR_LO` | 0x166, 0x167 | 1 |
| `MDASM46_AR`, `MDASM46_SCR` | 0x170, 0x176 | 2 |
| `MCR` | 0x206 | 2 |
| `MCPSM_SCR_HI`, `MCPSM_SCR_LO` | 0x216, 0x217 | 1 |
| `MIRSM_SR[0..2]`, `MIRSM_ER[0..2]`, `MIRSM_RPR[0..2]` | 0x300, 0x304, 0x306, 0x40 apart | 2 |

No read of a timer's register changes anything. A program's read of the
controller lets the stores before it arrive.

## Tests

| Target | Proves |
| --- | --- |
| `sc560002_test_intc` | Priorities, vectors and masks, the registers and the gaps between them, the stores on their way, snapshots, and the lanes of a register. |
| `sc560002_test_mios` | The counters against the unit's counts and against counting one by one, the compares, the captures and their edge train, flags and sources, accesses of each width, the reports of what is not modelled, snapshots. |
| `sc560002_test_interrupt_timing` | On every engine: after how many instructions a forced request is taken, uncached and cached, around `idly4`, and behind a cold cache line; and that users cannot write the levels. |
