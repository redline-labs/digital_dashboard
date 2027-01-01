---
title: sc560002 errors, clock and reset
parent: Simulators
nav_order: 5.73
---

# sc560002 errors, clock and reset

## Overview

The parts of the SC560002 that keep it running and tell when something is wrong: the
memory error modules, the signature register, the clock synthesizer and the reset block.
The flash has [its own page](sc560002-flash.html).

The synthesizer is the FMPLL of the MPC5554 and the reset block the MMC2107's. No manual
of the error modules and the signature register is public. What is called measured here
was measured on a unit in November and December 2026. Bits are numbered from the lowest;
the manuals number them from the highest.

## Using it

In the library `sc560002_system`:

| Header | |
| --- | --- |
| `sc560002/error_logic.h` | `ErrFlags`, the two error modules; `ErrState`, what they share; `InjectionProbe`; `MemDefects`, faulty memory cells. |
| `sc560002/memory_upsets.h` | `MemoryUpsets`: RAM cells that change by themselves. |
| `sc560002/misr.h` | `Misr`, the signature register. |
| `sc560002/pll.h` | `Pll`, the clock synthesizer. |
| `sc560002/reset_controller.h` | `ResetController`. |
| `sc560002/plain_page.h` | `PlainPage`: registers whose function is not known, as storage. The first write that changes one is logged. |

Each is an `mcore::Device`. [`Sc560002`](sc560002.html) connects them: the error output to
a net, the synthesizer's and the core's requests to the reset block, and the time that a
software reset takes.

What a board gives the reset block:

| | |
| --- | --- |
| `connect_power_good` | The supply, and a salt for the RAM's content at each power-on. Chips that have to see a change of the supply first are connected to the net first. |
| `connect_external_reset` | The /RESET pin as an input: when a chip will pulse it, and what to call when it has. |
| `reset_out()` | The pin as the chips around see it, up and down at the end of each reset. |
| `reset_vbr` | The vector table that the core starts from. |
| `enter_bootloader`, `set_boot_return` | For a run without the boot loader's code: the program has jumped into it, and the core stops until a reset, or until the loader's software reset after a time. |

## Error modules

Two pages with a register of flags each: F5 at 0xF50000 is the flash's, D5 at 0xD50000
most likely that of the cache and the RAM.

| Module | Name | Offset | |
| --- | --- | --- | --- |
| both | `FLAGS` | 0x000 | Bit 1 a corrected error, bit 2 an uncorrectable one. Bit 0 was never seen set. Writing 1 clears. |
| F5 | `ERRINJ_LO` | 0x104 | The injection mask's low word. |
| F5 | | 0x200–0x213 | Five control words, below. |
| D5 | `ERRINJ_HI` | 0x108 | The mask's high word. |
| D5 | | 0x200–0x20B | The [signature register](#signature-register). |

All are 32 bits wide. Every other word of the two pages is a transfer error (measured up
to 0x21C).

A flag of D5 drives the chip's error output. Flags of F5 do not reach it: a monitor on the
board took a corrected error in both modules as an error, and an uncorrectable one in F5
alone not.

A reset clears flags and masks. On a unit that could not be seen, because the boot loader
writes them before anything else can read them.

### F5's control words

What they do is not known. +0x200 is 0x1000 after a reset and the other four are 0.
Writing +0x200 bit 12, +0x204 bit 0 and +0x20C, as software does, changes no flag, no
signature and no read.

Bits 2:1 of +0x204 start something, most likely a second signature register. With bit 1
set +0x208 reads 0xFFFFFFFF, with bit 2 alone 0xFFFFFF00, and +0x210 changes with every
access on the bus while either is set. Both keep their value when the bits are cleared.
The model stores all five and does none of this.

### Error injection

With a mask software provokes an error to see that the modules work. The word at 0xE0000C
reads the mask's high word. When the mask's two words differ at that read, a store of the
value that was read raises bit 1 in both modules. MCR.EER of the flash stays clear.

- Any difference does, by one bit or all. Equal words never flag.
- The value carries it: through moves, through arithmetic, over 400 instructions. The
  same number from elsewhere does not flag.
- The store may go anywhere, RAM or a register, and lands, except one into `ERRINJ_LO`,
  which is dropped. So copying the high word into the low one works only when they are
  equal already.
- The mask corrupts nothing in memory.

The model sees only a store into `ERRINJ_LO`: a read of 0xE0000C marks the next one,
whatever it stores. Elsewhere on the page at 0xE00000 the model reads ones. A mask that is
written by bytes or halfwords is stored and masks nothing; what a unit does then was not
measured.

### Memory defects

`MemDefects` are cells of the flash or the RAM that read inverted. The code covers 64
bits. A data read of any part of such a word decodes it whole and raises a flag in both
modules:

| Wrong bits in the word | Flag | The read gives |
| --- | --- | --- |
| odd | bit 1, corrected | the right data |
| even | bit 2, uncorrectable | the wrong data |

Defects of one word add up, so two single ones are an uncorrectable error. Instruction
fetches, and the literals that `lrw`, `jmpi` and `jsri` read, meet none. That the code
covers 64 bits follows from the mask's width and the flash.

### RAM that was never written

On a unit, an access to a word of RAM that has not been written since the power-on did one
of three things: it read a value with bit 1 raised in both modules, it took the access
error, or it hung the core so that not even an interrupt came. Reads of a word and of a
byte and a store of a halfword all did each, and the same access changed from one power-on
to the next. What decides it is not known. The model does none of it. It gives the RAM a
pseudo-random content at each power-on, and the cache's arrays another.

## Signature register

At 0xD50200, a multiple-input signature register on the bus, with which software checks
the flash.

| Name | Offset | |
| --- | --- | --- |
| `CTL` | 0x0 | Bit 0 runs it. Stopped, it keeps the signature. |
| `SIGNATURE` | 0x4 | Any write clears it. |
| | 0x8 | Reads 0. |

From 0xC on the page is a transfer error. While it runs, it takes each 32-bit word that
the core reads as data from the flash or the RAM, in order. Instruction fetches, reads of
bytes and halfwords and reads of registers do not count. For each word:

```
s = (s << 1) ^ (bit 31 of s ? 0x00400007 : 0) ^ word
```

The seed is 0, and nothing is reflected or inverted at the end. `Misr::over` computes the
signature of a range as software would get it.

After a software reset a unit read the same signature as before. Whether the reset keeps
it, or the boot loader had computed it again by then, is not known. The model clears both
registers at every reset.

## Clock synthesizer

At 0xDC0000, in the layout of the MPC5554's FMPLL (reference manual, 11.3.1). From the
8 MHz crystal:

```
f = 8 MHz x (MFD + 4) / ((PREDIV + 1) x 2^RFD)
```

The core runs at that clock from the write on, and the timers, the serial interface and
the CAN modules that take the system clock with it, whether the synthesizer has locked or
not. The modulation itself, about 1 % of the clock, is not modelled, only the calibration
that starts it.

### Registers

`SYNCR`, 32 bits at +0, 0x01100000 after a reset (MFD 2, RFD 2: 12 MHz). That value is the
MPC5554 manual's (figure 11-8). On a unit it was not read.

| Bits | Name | |
| --- | --- | --- |
| 30:28 | PREDIV | Divides the reference. |
| 27:23 | MFD | Multiplies. |
| 21:19 | RFD | Divides the output. |
| 18 | LOCEN | Detects the loss of the reference. |
| 17 | LOLRE | A loss of lock resets the chip. |
| 16 | LOCRE | A loss of the reference resets the chip. |
| 15 | DISCLK | Turns CLKOUT off. No effect was seen. |
| 14 | LOLIRQ | Interrupt at a loss of lock. |
| 13 | LOCIRQ | Interrupt at a loss of the reference. |
| 12 | RATE | The modulation's rate. |
| 11:10 | DEPTH | Its depth, 0 for none. |
| 9:0 | EXP | The expected difference, for the calibration. |

LOLRE is at bit 17, measured: with it set a change of MFD or of DEPTH resets the unit, and
with bit 15 alone it does not. The places of the other control bits are the MPC5554's.
LOCEN, LOCRE, LOLIRQ and LOCIRQ were set on a unit, but no reset by LOCRE was tried.

`SYNSR`, 32 bits at +4:

| Bit | Name | |
| --- | --- | --- |
| 9 | LOLF | There was an unexpected loss of lock. 1 clears it. |
| 8 | LOC | The reference is missing now, if LOCEN is set. |
| 7 | MODE | Reads 1: the clock is the synthesizer's. |
| 6 | PLLSEL | Reads 1. |
| 5 | PLLREF | Reads 1: the reference is a crystal. |
| 4 | LOCKS | Locked, with no unexpected loss since the last one on purpose. |
| 3 | LOCK | Locked. |
| 2 | LOCF | The reference was lost. 1 clears it. |
| 1 | CALDONE | The calibration is over. |
| 0 | CALPASS | It has passed. |

It reads 0xF8 when locked without modulation and 0xFB with it. A write touches only the
bytes it covers, in SYNCR and for the two flags (measured). Past +7 the model reads 0,
drops writes and counts a bad access.

### Losing the lock on purpose

A change of MFD or PREDIV, or of DEPTH, to 0 as well, clears LOCK, LOCKS, CALDONE and
CALPASS at once: SYNSR reads 0xE0. A change of RFD moves no bit. The time until the
relock, measured:

| Change | Relock | A unit's range |
| --- | --- | --- |
| DEPTH to 0 | 27 µs | |
| MFD, any step | 200 µs | 186–227 µs, for steps of one and of four |
| PREDIV up, a slower reference | 417 µs | 410–423 µs |
| PREDIV down | 212 µs | |
| DEPTH to another value than 0, or MFD while modulating | 2.61 ms | with a calibration |

With a calibration CALPASS comes after 7 µs, CALDONE after 2.18 ms, and LOCK and LOCKS
after 2.61 ms. A calibration that fails leaves CALPASS clear. That an MFD change while
modulating takes as long as a change of DEPTH is assumed. In 2 of 16 relocks the unit's
LOCKS came one read, about 1 µs, after LOCK. The model sets both together.

None of this sets LOLF, unless LOLIRQ is set. That exception is the manual's (the note to
table 11-6). The unit's runs had LOLIRQ clear. The model follows it and logs an error.

### Unexpected losses

A loss by itself clears LOCK and LOCKS and sets LOLF. LOCKS stays clear after the relock,
until the next loss on purpose: 0x2EB, and then 0x2F8.

A change of RATE alone while modulating is such a loss (measured):

| After the write | |
| --- | --- |
| 1.4 µs | LOCK and LOCKS clear, LOLF sets: 0x2E3. The unit lost them between 1.1 and 1.7 µs after setting RATE, and once before the first read at 0.4 µs after clearing it. |
| 8 µs | CALDONE clears. CALPASS stays. |
| 2.133 ms | CALDONE returns. |
| 2.562 ms | LOCK returns, LOCKS does not. |

With LOLRE set the model asks for the reset at the write.

### Losing the reference

On a unit the crystal was shorted, with LOCEN and both interrupt enables set:

- LOLF, LOC and LOCF set, and LOCK and the calibration's bits clear: 0x3E4. One read had
  0x3E7 first.
- The synthesizer clocks itself. From 80 MHz the core ran on at 20 MHz, within 10 %. What
  it does at other dividers is not known, nor how fast it is just after the loss.
- LOC follows the reference: 0x2E4 when it is back. LOCF and LOLF stay.
- LOCK never returns, whatever is written to SYNCR, until a reset.

The model runs at 20 MHz whatever the dividers, and with LOCEN clear as well. Neither was
measured.

### Resets and interrupts

The synthesizer asks the reset block for a reset

- with the cause LOL at any loss of lock with LOLRE set, those on purpose included, or when
  LOLRE is set without a lock;
- with the cause LOC at a loss of the reference with LOCEN and LOCRE set, or when LOCRE is
  set with LOCF and LOCEN set.

One that a register write causes comes before the next instruction. After a reset the
synthesizer is locked, on the crystal again, and its flags are clear, because the chip's
reset waits for the lock (manual, 11.4.2.5.1).

The interrupts never come: a unit's interrupt controller showed no request at any level
with LOLIRQ and LOCIRQ set, through a RATE change and a loss of the reference. The model
counts in `interrupt_requests` what the manual would have.

## Resets

The reset block is at 0xFB0000:

| Name | Offset | |
| --- | --- | --- |
| `RCR` | 0 | 8 bits. SOFTRST, bit 7, resets the chip. FRCRSTOUT, bit 6, would drive the RSTOUT pin; it is stored. |
| `RSR` | 1 | 8 bits, read only. The cause of the last reset. |

The two bytes after them read 0 whatever is written, and a wider write counts by the bytes
it covers: a halfword of 0x8000 at +0 resets (measured). In the model the next 12 bytes
are storage and the page repeats every 16. What a unit does there was not tried.

| RSR | Cause | |
| --- | --- | --- |
| 0x20 | SOFT | RCR's SOFTRST. Measured. |
| 0x10 | WDR | A watchdog, which the chip most likely does not have. |
| 0x08 | POR | Power-on. Measured: it does not set EXT too. |
| 0x04 | EXT | The /RESET pin. |
| 0x02 | LOC | The synthesizer lost its reference. |
| 0x01 | LOL | It lost its lock. |

The model keeps one cause. The MMC2107's manual (5.6.2) allows several at once. Whether
this chip ever shows two is not known.

Nothing answers where the MMC2107 has its watchdog, at 0xC70000, and a unit ran for hours
without any being served. There is no cause for a low voltage: a unit whose supply fell
ran on without a reset until its board's regulator dropped out, and came back with POR
alone. What a dip does that stops the core without that is not known.

### What a reset does

Every reset resets all devices of the chip and starts the core from the vector table.
The RAM, the flash and the chips around keep what they hold, except that a power-on
leaves the RAM undefined. While the supply is off nothing in the chip runs, and a flash
operation is aborted.

A software reset holds the core for 160.5 µs, and 200 µs longer when the synthesizer's
dividers or its depth are not those of a reset and it has to lock again. Measured were
0.18 ms and 0.17 ms more, from 24 and from 80 MHz alike. The other causes take no time in
the model; they were not measured.

A power-on takes a unit about 11 ms from the rise of the supply to the first instruction:
the board's reset, the oscillator's start and the lock, in parts that are not known. In the
model the core starts at once.

## Faults

Under the prefix that each device is given, here the chip's:

| Point | Effect | |
| --- | --- | --- |
| `soc.pll.lock` | `nolock` | The synthesizer never locks. |
| | `unlock` | It loses its lock. |
| | `loc` | It loses the reference. |
| | `calfail` | The next `value` calibrations fail, or all with a negative number. The fault's end stops it. |
| | `lockdelay` | Every relock takes `value` microseconds instead of the measured time; 0 is at once. CALPASS and CALDONE come no later than the lock. |
| `soc.ecc.defect` | `flip` | The bits set in `bits` of the 32-bit word at the argument `addr` read inverted. |
| `soc.ram` | `xor` | The bits set in `bits` flip, once. |
| | `set` | The cells take the value `bits`. |
| | `hold` | The same, again at each tick of the fault's window. |
| | `fill` | The low byte of `bits` goes all over the block. |
| `soc.reset.pulse` | `ext`, `loc`, `lol`, `wdr`, `soft` | A reset with that cause. |

`soc.ram` takes its cells from the arguments `addr` and `size`: 1, 2 or 4 bytes, 4 if not
given, and any number for `fill`. With `ptr` they are `addr` bytes past the address that
the word at `ptr` holds. It can wait for an instruction instead of a time. It is no access
of the core, so no protection stops it and it raises no error.

## Debugger names

`errF5`, `errD5`, `misr`, `pll` and `reset`, each with the register names above.

## How it was checked

As the [flash](sc560002-flash.html#how-it-was-checked), together with it: the same random
steps on this model and on the one it was ported from, without a difference but for
unaligned accesses from the host, which a core cannot make. The model of the synthesizer
that this one was ported from was also run against the unit's logs of a RATE change: every
value of SYNSR, and its time within 3 µs or 3 %, and 15 % for the steps of MFD.

## Tests

| Target | Proves |
| --- | --- |
| `sc560002_test_errors` | Flags, the error output, what answers on the two pages, injection, defects, RAM upsets at a time and at an instruction, and the signature register on every engine. |
| `sc560002_test_pll` | The clock of each divider, every relock's time, a RATE change, losses, the flags, resets, calibrations that fail, and the fault point. |
| `sc560002_test_reset` | The registers, causes, the hold of a software reset, the supply, the undefined RAM, the /RESET pin both ways, and the absent boot loader. |
| `sc560002_test_pages` | `PlainPage`. |
