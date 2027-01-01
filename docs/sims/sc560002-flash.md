---
title: sc560002 flash
parent: Simulators
nav_order: 5.735
---

# sc560002 flash

## Overview

The SC560002's flash: 1.5 MiB at address 0, its controller at 0xF60000, the code that
corrects its errors, the words that its maker left to test that code, and the page that
identifies the chip.

The controller is the H7Fa flash module of the MPC5553 and MPC5554 (reference manual,
chapter 13), not the CMFR of the MMC2107, whose registers are laid out otherwise. The
registers and the sequences follow that chapter, the times and the code a unit that was
measured in November and December 2026. What is called measured here is from there.

Bits are numbered from the lowest. The manual numbers them from the highest.

## Using it

In the library `sc560002_system`:

| Header | |
| --- | --- |
| `sc560002/flash_controller.h` | `FlashController`: registers, programming, erasing, the code. |
| `sc560002/test_words.h` | `FlashTestWords`: the window at 0x2800. `test_words::factory` is its content as a formula. |
| `sc560002/flash_module.h` | `flash_module::make`: the page at 0xFF0000. |

`FlashController` is a device and also the target of the stores that a program makes into
the flash, which the chip connects:

```cpp
machine.mem.set_flash_write_port(flash.get());
flash->on_erased = [words](uint32_t base, uint32_t size) {
    if (map::kTestWords - base < size) {
        words->erased();
    }
};
```

| | |
| --- | --- |
| `counts()` | Programs, erases, blocks erased, operations on locked blocks, failures, problems, and the seconds that programs and erases took. |
| `array_changed()` | Whether the flash has been programmed or erased since it was built. |
| `stale_checks()`, `set_stale_checks()` | The check bits that do not fit their data. Keep them, and `FlashTestWords::present()`, with an image of the flash: the bytes alone do not show them. |
| `FlashTestWords::reads()` | Reads that met an error: uncached, filling a line, hitting one. |

What software does against the manual, or where the manual does not settle what follows,
is logged as an error and counted in `counts().problems`. The first 20 are logged.

## Blocks

| Space | Blocks | Addresses | Lock and select bits |
| --- | --- | --- | --- |
| Low | 16 of 16 KiB | 0x000000–0x03FFFF | LLOCK, LSEL 15:0 |
| Mid | 2 of 128 KiB | 0x040000–0x07FFFF | MLOCK, MSEL 17:16 |
| High | 8 of 128 KiB | 0x080000–0x17FFFF | HLOCK, HBSEL 7:0 |

Bit n is block n, in the low and in the high space (measured). The manual numbers LLOCK
the other way round. On a unit every word up to 0x17FFF7 was programmed, read back, also
after a power cycle, and ran as code from high blocks 3 to 7 in the same number of
cycles. The last word of the array reads. Past 0x17FFFF everything is a transfer error.

There is no shadow row that reads. In the MPC5554 it is at 0xFFFC00 to 0xFFFFFF and holds
the lock registers' reset values and the censorship word. On a unit every read tried
there is a transfer error, as all of the page above 0xFF000B is. Whether a store there
does something inside a program or erase sequence, and whether the chip has the row
somewhere else, is not known. Nobody tried, because a wrong program of the censorship
word could lock the unit for good. The model has none.

## Registers

| Name | Offset | |
| --- | --- | --- |
| `MCR` | 0x00 | Control and status, below. |
| `LMLR` | 0x04 | Locks of the low and mid blocks. The password 0xA1A11111 sets LME, bit 31, and from then on SLOCK 20, MLOCK 17:16 and LLOCK 15:0 can be written. MLOCK 19:18, of blocks that do not exist, stay 1. |
| `HLR` | 0x08 | Locks of the high blocks. Password 0xB2B22222, which sets HBE, bit 31. HLOCK 7:0 can be written, 27:8 stay 1. |
| `SLMLR` | 0x0C | A second set of low and mid locks, with SLE 31 and SSLOCK 20. Password 0xC3C33333. A block is locked if either set locks it. |
| `LMSR` | 0x10 | Low and mid blocks to erase. Fixed once the erase's store is made. |
| `HSR` | 0x14 | High blocks to erase. |
| `AR` | 0x18 | The page where a program failed. Read only. |
| `BIUCR` | 0x1C | The bus interface. Stored; 0x0000FF00 after a reset. Software toggles BFEN to empty the read buffers, which the model does not have. |
| `BIUAPR` | 0x20 | Stored; 0xFFFFFFFF after a reset, bits 9:0 can be written. |

All are 32 bits wide, and these names are what a debugger reads them by. An access to part
of a register touches the bytes it covers. Of the writes that was measured for EER alone;
the others were left alone on purpose, as a wrong one could damage the flash. Past 0x23
the model reads 0, drops writes and counts a bad access.

After a reset every block is locked: LMLR and SLMLR read 0x001FFFFF, HLR 0x0FFFFFFF. The
MPC5554 takes these from its shadow row. What a unit has straight after a reset was not
read, because a boot loader had run before. SLOCK and SSLOCK are stored and lock nothing.

### MCR

0x05303600 after a reset, on a unit too.

| Bits | Name | |
| --- | --- | --- |
| 27:24 | SIZE | 5: 1.5 MiB. |
| 22:20 | LAS | 3: sixteen low blocks of 16 KiB. |
| 16 | MAS | 0: two mid blocks of 128 KiB. |
| 15 | EER | A read had an uncorrectable error. 1 clears it. |
| 14 | RWE | A read of a block in operation. 1 clears it. Never set by the model. |
| 13:12 | | Read 1. |
| 11 | PEAS | The shadow row is in use. Reads 0. |
| 10 | DONE | No operation runs. |
| 9 | PEG | The last operation succeeded. |
| 6 | STOP | Stop mode. |
| 4 | PGM | Program. |
| 3 | PSUS | Suspends a program. |
| 2 | ERS | Erase. |
| 1 | ESUS | Suspends an erase. |
| 0 | EHV | The high voltage: starts and ends the operation. |

Of a write that changes several control bits only the highest takes effect, in the order
STOP, ERS, PGM, EHV, ESUS or PSUS (manual, table 13-7).

## Programming

1. Set PGM.
2. Store a word into the array. This first store, the interlock write, fixes the page of
   32 bytes. More words of the page may follow. The last one counts, and words without a
   store stay as they are.
3. Set EHV and wait for DONE. PEG tells whether it worked.
4. Clear EHV. The next store would begin another page.
5. Clear PGM.

Programming clears bits. The page ends as the AND of what was there and what was stored,
and it changes when the operation ends. A program that asks a programmed cell to be 1
again, data or check bit, fails: PEG is clear and AR has the page.

## Erasing

1. Set ERS.
2. Select blocks in LMSR and HSR.
3. Store anything anywhere in the array.
4. Set EHV and wait for DONE.
5. Clear EHV, then ERS.

The selected blocks that are not locked become ones, the lowest first.

## Locked blocks

A program or an erase of a locked block changes nothing, takes no time and sets DONE and
PEG like one that worked (measured for a program: MCR reads 0x05303611 at the first
poll). Only reading back tells. An erase of locked and unlocked blocks erases the unlocked
ones in their time. The model logs each, because software should not cause it.

## Times

From EHV to DONE, measured:

| Operation | Time |
| --- | --- |
| Program, with cells to program | 4.28 µs + 0.97 µs for each pulse, and 1 µs more in a high block |
| Program, with none | 0.9 µs |
| Program that fails | 1.69 ms; the unit took 1.69 to 2.31 |
| Erase of a 16 KiB block | 162 ms; the unit took 160.8 to 163.1 |
| Erase of a 128 KiB block | 236 ms; the unit took 226.3 to 240.5 |

An erase takes the sum of its blocks, and what they hold makes no clear difference (two
low blocks took 325.6 ms, two high ones 472.7 ms). The unit's program times were read by a
routine that adds 0.5 µs: 4.78 µs and 0.97 µs a pulse for 1 to 16 pulses, and 1.40 µs with
nothing to program. The MPC5554's data sheet has 10 µs for a doubleword, 22 µs for a page,
265 and 500 ms as typical values, 1.1 to 2.1 times as much.

Not measured, and taken as follows:

- A mid block programs like a low one and erases like a high one.
- A program with nothing to do takes no extra microsecond in a high block.

### Pulses

A doubleword has 72 cells: 64 of data and 8 of the code's check bits. They are programmed
in up to four pulses of 18 cells, one for each group that has a cell to program:

| Data bits | Check bits |
| --- | --- |
| 0–13 | four of the eight |
| 14–31 | |
| 32–49 | |
| 50–63 | the other four |

Bit 0 is the lowest of the second word. A programmed data bit also programs the check
bits of its column of the code. The pulses of a page are those of its doublewords added
up. As the unit's routine timed it:

| Programmed | Low block | High block |
| --- | --- | --- |
| A doubleword of a word and its complement, most values | 8.5–8.8 µs | 9.8 µs |
| A page of them | 20.3 µs | 21.3 µs |
| A page with every other word 0 and the rest ones | 12.5 µs | 13.6–13.9 µs |

One bit alone takes two pulses for bits 0 to 14, 30 and 48 to 63, and three for the
others. Bits 50 and 51 together take one pulse, and so do bits 56 to 63. Where a program
comes in a run makes no difference.

## The error code

Each doubleword has 8 check bits of a (72, 64) code that corrects one wrong bit and
detects two. Its columns have odd weight: 32 of three bits and 32 of five. The check bits
of an erased doubleword are all ones.

The check bits are cells too. A doubleword that is programmed a second time without an
erase holds the AND of both values, and the AND of their check bits, which often do not
fit any more. `ecc_read()` decodes such a word as the unit does, by its syndrome:

| Syndrome | A read gives |
| --- | --- |
| 0 | The data. |
| One bit: a check bit is wrong | The data, without a flag. |
| A data bit's column | The data with that bit flipped, without a flag. |
| Any other | The data, and the flag of an uncorrectable error. |

The second program itself fails, after the time of a failed one. All ones over programmed
data fail as well and leave data and check bits as they were. The same data again passes.
Other data that only clears more bits fails and flags, as the code says.

The code is fitted to the unit: to the times of 3,299 programs and to 1,344 doublewords
that were programmed twice, of which 577 flagged and 109 read with one bit flipped. Before
the last 512 of those it predicted 505 of them, each corrected bit included. A code that
flags every syndrome but 0 fits none. The times alone fix the groups, and every code that
gives them gives the same time for every doubleword. Whether another code fits
everything is not known: a search was given up after 25 minutes.

Two syndromes behave otherwise, and the model does not follow. With 0x32 and 0x23, both of
weight 3, the unit reads the word with the error clean and without a flag, and a read of
the doubleword's other word raises the flag of module D5 alone, with neither F5's nor EER.
That held in all 54 trials with the 18 pairs of bits that leave them. Why is not known. The
model flags them as any other; no test word leaves either.

Only the window of the test words reads through the code and raises flags. Everywhere
else the model gives the array's bytes, so a doubleword programmed twice there shows no
error. Errors of cells anywhere are a [fault point](sc560002-system.html#memory-defects).

## Test words

From 0x2800 to 0x37FF the chip's maker left words that read as an uncorrectable error, for
software to see that the error logic works. A read returns the word and raises flags. It
causes no exception.

The window has 128 lines of 32 bytes. Line n = 32q + k is all ones if n + q is even and
all zeros otherwise, except for its doubleword n mod 4, which has two bits the other way:
bit h of the first word and bit 31 - h of the second, with h = 4⌊k/4⌋ + (k + q) mod 4. All
512 doublewords of a unit fit. Most likely the check bits are those of the line's base;
they cannot be read.

| | Flag 4 of F5 | `MCR.EER` | Flag 4 of D5 |
| --- | --- | --- | --- |
| Uncached read | yes | yes | |
| Cached, the read fills its line | yes | yes | yes |
| Cached, the read hits | | | |

The flags are in the two [error modules](sc560002-system.html#error-modules). They are the
line's: any word of the 32 bytes raises them, and 0x3800 raises none. The machine's cost
model decides whether a read filled its line. On a unit that was measured for the cached
read of one word in each of the 128 lines.

Two details of the unit are left out:

- EER rises only if the array itself is read. A read that the flash's line buffer
  serves, such as 0x2808 right after 0x2800 or the same word again, raises F5's flag
  without EER. The model raises EER with each uncached read.
- The fill of a line that the flash had fetched ahead (0x2810 after 0x2800) raises F5's
  flag alone.

The words are cells. An erase of low block 0 takes them away, and then the window reads
what is programmed there, through the code: a line with an uncorrectable doubleword
raises the flags, a clean one does not. Resets do not bring them back, and software that
checks for the flags fails from then on.

Programming a doubleword twice can make them again. Whether that flags depends on the
pair of bits alone, not on the address. Of the pairs in the window:

- On a base of ones, each write clearing one of the two bits, h = 0, 2, 3, 5, 24, 25, 27
  and 31 flag.
- On a base of zeros, each write setting half of the others, h = 0 to 7, 24, 25, 27 and 31
  flag for some way of halving.
- h = 8 to 23 never do.

So 40 of the 128 can be made exactly. With the pairs of the others moved to one that flags,
a copy of the window gave the same flags as the original in every kind of read.

## The flash module's page

At 0xFF0000 a unit answers at twelve bytes, at every width, and gives a transfer error for
the rest of the page (measured November 2026). No manual of it is public. It is a
`PlainPage`: storage that a reset puts back.

| Offset | Out of reset | |
| --- | --- | --- |
| +0 | 0x0608 | Most likely the configuration, as UC3FMCR is in the MPC565. What the bits do is not known. Software clears bit 5, which reads 0 already. |
| +2 | 0x0000 | |
| +4 | 0x0088 | |
| +6 | 0x4DA7 | The chip's identification. The high byte is the family. |
| +8 | 0x0000 | Possibly a control register, as UC3FCTL is. Software writes 0. |
| +A | 0x0000 | |

Three families are known, 0x4D, 0x4E and 0x4F. They most likely have 1.5 MiB, 1 MiB and
768 KiB of flash: software unlocks eight, four and two high blocks for them.

## What the manual leaves open

| Case | The model |
| --- | --- |
| A store into the array while EHV is set | Dropped |
| A second interlock write of an erase | Ignored |
| A program's store that is not an aligned word, or is outside the page | Dropped |
| A program outside the array | Nothing changes, PEG is clear, AR has the page |
| An erase with no block selected | Nothing changes, PEG is set |
| EHV cleared before DONE, or a reset during an operation | PEG is clear. The bytes stay as they were, where the manual calls them indeterminate |

What the manual forbids has no effect, as it says: ERS set with PGM or STOP set, PGM set
with ERS or STOP set, EHV set without an interlock write, ERS or PGM cleared while EHV is
set, or a write of LMSR or HSR after the interlock write.

Not modelled: suspending an operation (ESUS, PSUS: a warning), stop mode (STOP is stored,
with a warning), and read-while-write errors. A read of a block in operation gives its old
bytes.

Outside a sequence a store into the array is a transfer error.

## What changes with the array

A finished operation changes what the core reads and what it fetches, on every engine,
and drops what was decoded or translated from there. Resets leave the array. A snapshot
holds the whole array once it has changed, and restoring an older one brings back the
array as built.

## How it was checked

The model was run against the one it was ported from, on a machine of each with the same
random register accesses, programs, erases, faults, clock changes, power cuts, resets and
snapshots, together with the devices of the [system page](sc560002-system.html): 7,000
runs of 400 or 500 steps and 60 of 3,000, comparing registers, times, counts, flags, and the
hash of the flash and the RAM.

Run on a model of the chip, the routines that timed the unit gave every program within
0.55 µs and every erase within 5 % of it. That was the model that this one was ported
from. This one has not been compared with a unit.

## Tests

| Target | Proves |
| --- | --- |
| `sc560002_test_flash` | Registers, passwords, the control bits' rules, sequences and what they refuse, locked blocks, pulses and times, erases, aborts, doublewords programmed twice as on the unit, snapshots, and code that is erased and programmed anew on every engine. |
| `sc560002_test_errors` | The test words: their content, their flags uncached, filling and hitting, read by a program on the machine, their erase, and making them again. |
| `sc560002_test_pages` | `PlainPage`, and the flash module's twelve bytes. |
