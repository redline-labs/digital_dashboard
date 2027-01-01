---
title: mcore hardware notes
parent: Simulators
nav_order: 5.65
---

# mcore hardware notes

## Overview

What [mcore](mcore.html) takes an M340 to do where that is not in a manual at
hand, or where a manual says something else. Cycles and the cache are in
[mcore timing](mcore-timing.html).

The core's own reference manual (MCORERM/AD) was not available. These were:

| Source | For |
| --- | --- |
| MMC2107 Technical Data | The programming model (section 6), the memory map, transfer errors, the modules' access rights. |
| AN2220 | The vector table, VBR, the saved registers, the alternate register file. |
| The MMC2107 driver library's manual | The PSR's bits. |
| binutils | Encodings and operand ranges. |
| GCC's `mcore.md` | How compiled code relies on an instruction, such as the `addc` and `subc` chains. |
| An SC560002 on a bench | Everything called measured here. It overrides the others. |

The MMC2107 is a relative with the same family of core, not this part.

## How it was checked

On 2026-12-06 every instruction word was run on the unit and on the simulator
this one was ported from, and compared by the vector it ended in, EPC, EPSR and
a hash of the registers, the control registers and a window of memory. It was
done from a default state, from three states of edge values, under the trace
modes, and from 32 states of random registers and memory. All of it agreed once
the semantics had taken over what the unit does differently; the random states
alone are 1,306,848 cases.

The sweep left out `stop`, `wait`, `doze`, `mtcr` to VBR and the four branches to
themselves, and the edge-value and random states left out the words that reach
memory or jump through a register. The port has not been compared with a unit;
its tests hold it to the same results.

## Instructions

| Instruction | |
| --- | --- |
| `lsl`, `lsr`, `asr` by a register | The count is bits 5:0 of ry. 32 to 63 shift everything out, and leave `asr` the sign. |
| `bgenr` | Counts from 32 to 63 give 0; the bits above 5 are ignored. |
| `xtrb0` to `xtrb3` | The byte goes to r1, and C is whether that byte is not 0. |
| `divs` | -2^31 / -1 is -2^31, without an exception. |
| `divu`, `divs` by 0 | Vector 3, with EPC at the divide and the register unchanged. |
| `loopt` | An illegal instruction, though table 6-1 of the MMC2107's data lists it. |
| `idly4` | Sets C, and holds interrupts off for four instructions ([below](#when-a-request-reaches-the-core)). |
| `jsr r15` | Goes to the old r15, and leaves the return address in it. |
| `ldq`, `stq` with a base in r4 to r7 | Run, with the base as it was before the instruction. |
| `ldm`, `stm` from r0 | 16 words, r0 to r15. |
| `ldm`, `stm` from r15 | 17 words: r15, then r0 to r15. |
| 0x000C, 0x000D | A dispatch without a name in any manual ([below](#the-dispatch-words)). |
| 0x000E, 0x000F | Illegal. |
| 0x4000 to 0x47FF | The accelerator interface: vector 12, in user mode too. |
| `mfcr`, `mtcr` of cr13 to cr31 | Illegal: there are 13 control registers. |

All of these were measured. binutils does not assemble `jsr r15` or the register
lists with those bases, but the core runs them and so does the decoder.

{: .note }
GDB's M·CORE simulator differs in three of them: shift counts from 64 up, the C of
`xtrb`, and `loopt`, which it runs.

### The dispatch words

0x000C and 0x000D subtract 1 from r12 and jump into a table in the 16 KB block
that the pc is in. The table is at

    (pc & ~0x3FFF) + 0x2000 * bit 0 of the word

and the target is its entry of 32 bytes by r4[7:0]. If r12 was already negative
before the subtraction, the target is 8 bytes into the table instead, whatever r4
has.

### Loads and stores

A load that is refused leaves its register as it was, and so does an `lrw`; a
store that is refused writes nothing. An `ldm`, `stm`, `ldq` or `stq` that is
refused at one word has moved the words before it.

## Control registers and the PSR

| PSR bits | |
| --- | --- |
| 0 | C, the condition |
| 1 | AF: the alternate register file is in use |
| 4 | FE: fast interrupts enabled |
| 6 | IE: interrupts enabled |
| 8 | EE: exceptions enabled. An error while it is clear is unrecoverable |
| 9 | MM: misaligned accesses allowed |
| 13 | TP: a trace exception is still to come |
| 15:14 | TM: the trace mode |
| 22:16 | VEC: the exception that is being handled |
| 31 | S: supervisor |

`mtcr`, `rte` and `rfi` can write the bits in 0xBF7FD7D3; bits 2, 3, 5, 11, 13,
23 and 30 read 0. The writable bits that are not in the table are kept and do
nothing here. VBR keeps bits 31:10. cr12, the global status register, reads 0 and
cannot be written. The global control register, EPSR, FPSR, EPC and FPC keep all
32 bits. Measured on 2026-12-06.

### Privilege

In user mode `mfcr`, `mtcr`, `psrset`, `psrclr`, `rte`, `rfi`, `stop`, `wait`
and `doze` take vector 5. `sync`, `idly4` and `trap` are for users too.

## Exceptions

The entry of vector n is the word at VBR + 4n: the handler's address, and in bit
0 whether the handler uses the alternate registers (AN2220).

| Vector | |
| --- | --- |
| 0 | Reset: only the address the core starts at |
| 1 | A misaligned access with MM clear, or a fetch from an odd address |
| 2 | An access error: the protection unit's, or a transfer error |
| 3 | Divide by zero |
| 4 | An illegal instruction |
| 5 | A privileged instruction in user mode |
| 6 | Trace |
| 7 | `bkpt` |
| 8 | Unrecoverable: any other error, `trap` or `bkpt` while EE is clear |
| 10 | An interrupt without a vector of its own |
| 11 | The same, fast |
| 12 | An accelerator word |
| 14, 15 | An address in no region of the protection unit: a fetch, a data access |
| 16 to 19 | `trap 0` to `trap 3` |
| 32 to 95 | The interrupt controller's |

Vectors 12, 14 and 15 were measured. So was vector 8 for `trap` and `bkpt`
(2026-11-25).

EPC is the instruction itself, for `trap` and `bkpt` as well, so a handler that
wants to go on has to step over it. For an interrupt and a trace it is the next
instruction, and for a fetch the address that was to be fetched.

An entry saves the PSR and the pc in EPSR and EPC, or for a fast interrupt in
FPSR and FPC. It then sets S, puts the vector's number in VEC, takes AF from bit
0 of the table's entry, and clears EE, IE, TM and the unnamed bits 10 and 12. A
fast interrupt clears FE too.

{: .note }
AN2220 reads as if a fast interrupt left EE set, and as if a normal request while
EE is clear were an unrecoverable error. The unit does neither (November 2026).

### Returns and odd addresses

`rte`, `rfi`, `jmp` and `jsr` ignore bit 0 of the address they go to
(2026-11-23, 2026-12-06). Only the literal of a `jmpi` or `jsri` can thus put the
core at an odd address: vector 1, with EPC the odd address.

### Trace

| TM | A trace exception comes after |
| --- | --- |
| 1 | every instruction |
| 2 | none |
| 3 | `bt`, `bf`, `br`, `bsr`, `jmp`, `jsr`, `jmpi`, `jsri` and the dispatch words, whether taken or not |

The driver library names modes 2 and 3 the other way round; this is what the
unit does (2026-12-06). The mode is the one the instruction began with, so the
`mtcr` that ends tracing is still traced and the one that starts it is not. An
instruction that took an exception itself is not traced, and neither is a `jmpi`
or `jsri` to an odd address, whose vector 1 comes instead.

`rte` and `rfi` are not traced. What they restore counts for the instructions
after them, and if that has TP set, a trace exception comes before the first of
those. `mtcr` cannot set TP.

## Interrupts

A fast request needs FE only. A normal one needs both IE and EE: while EE is
clear it waits, and is no unrecoverable error (November 2026).

### When a request reaches the core

Measured in December 2026 (the 16th to the 26th) with an interrupt forced by a
store to the controller, at each place around the instructions that mask and
enable it. `idly4` was first measured in November.

Cached code runs ahead of its stores to the controller. It does not where the
protection unit is on and permission bit 6 is set on the controller's page: there
the core waits for its stores and behaves as uncached code does.

| | The core waits, or code is uncached | Code runs ahead |
| --- | --- | --- |
| A store to the controller shows at the core after | 2 cycles | 6 cycles |
| Instructions between one that enables interrupts and a request it lets in | 1 | 2 |
| A request that comes while an `idly4` runs | waits for its four instructions | is taken before the `idly4` |
| A `jsri` among those four | counts as one | counts as two |

The instructions that enable are `psrset`, `mtcr` to the PSR, `rte` and `rfi`. A
request that only the second instruction after one of these still held back is
also taken before an `idly4`.

Code that runs ahead has one more wait. A store from byte 10 of its cache line on
comes after the fetch has asked for the next line, and if the cache does not hold
that line, the store goes once the line has come.
`Machine::line_fetched_before_a_store()` names the line, and the controller
holds the store back until `line_fetched()`.

Three things are not as on the unit, or not known to be. Of the cases with six
cycles it has one of five, a store in the second half of a 32-bit word of code.
From uncached code in RAM it took a normal request one instruction after the
store and a fast one after two, where both take two cycles here. And the page
whose bit 6 counts is fixed at 0xE10000, where the SC560002 has its controller;
for stores to other pages the bit is kept and has no effect.

### wait, doze and stop

All three sleep until an interrupt that is enabled, with EPC the instruction
after. The unit wakes for a request that is already pending, but one timer
compare's interrupt did not wake it, which the simulator's does. Which clocks each
mode stops is not known, and the three are the same here.

## Data accesses

### Alignment

With MM clear a misaligned access takes vector 1 and is not made. With MM set it
is made at the address as it is, big-endian from there, and the protection unit
checks both of its ends. An access that lies in two regions of the memory map is
made byte by byte, each to the region it falls in, and a store with any byte in
the flash is refused whole. How the bus splits such an access is the model's
choice: no manual says, and it was not measured.

### Transfer errors

An access that nothing answers ends in an access error: a module or the bus
monitor ends the cycle with a transfer error (MMC2107 2.3 with note 1 of Table
2-1, 19.3.4, 19.8.1 and 19.10). On the unit this holds for loads, stores and
fetches behind the end of the flash and of the RAM, with no mirror of the memory,
no erased bytes and no hang (2026-12-12).

A store into the flash is a transfer error too, unless a flash controller with a
program or erase sequence open takes it through `FlashWritePort` (the MMC2107's
CMFR chapter). Loads from the flash have no such case.

A user's access to a register for supervisors only has no effect and is a
transfer error (MMC2107 tables 7-1 and 12-1). Which registers those are is the
chip's, in `Placement::supervisor`.

### Literals

The protection unit does not check the literals of `lrw`, `jmpi` and `jsri`: they
can be read from a region that only permits execution (2026-11-23). Within the
code view the machine checks nothing of them. Outside it a literal is a data read
that can end in a transfer error.

### Fetches

A fetch from where nothing is mapped is an access error with EPC the target.
Erased flash does not stop a program: 0xFFFF is a `bsr` to itself.

A supervisor's fetch from the core's own space never ends. The bus hangs, no
exception or interrupt comes, and only a reset helps (2026-11-23). A user's is
refused while the protection unit is on.

## The protection unit

No manual of it is at hand. This was measured on 2026-11-23, and 2026-12-12 and
-26. It is at 0xFFF00000 to 0xFFF7FFFF and decodes bits 9:0 of the address, so
its registers repeat every 1 KB, and those below +0x200 every 64 bytes.

| Offset | |
| --- | --- |
| +0x000 | Control |
| +0x004 | Status of the last access error, read-only |
| +0x008 | Bits 5:0: the region that refused an access last. Bit 16 is set with it, and cleared by a user's access to the core's space. Bits 13:8 count while the unit is on, and 29:24 only store |
| +0x00C | The address last refused, not by a transfer error; for a fetch, that of the word after |
| +0x010, +0x014 | Only store |
| +0x018, +0x01C | One register: the 1 KB page of the address last refused, unless that was in the core's space |
| +0x020, +0x030 | What the port last read or was given |
| +0x024, +0x034 | The port to the region in bits 5:0 of +0x008 |
| +0x028, +0x038 | The port to region 0 |
| +0x02C, +0x03C | The port to the region while bit 16 of +0x008 is set, otherwise to region 0 |
| +0x200 | 32 regions of two words, and behind them 64 words that only store |

The port reads word 1 of a region with bits 1:0 of its word 0, leaves that in
+0x020 and the rest of word 0 in +0x018. A write to +0x024 stores both words,
word 0 from +0x018.

A write of a byte or halfword sets the whole register: what is written in its
lanes and 0 in the others, but bits 7:0 always get the low byte of what is
written.

| Control | |
| --- | --- |
| bit 0 | The unit is on |
| bit 3 | Written 1: clears bit 16 of +0x008 |
| bit 7 | Kept; what it does is not known |
| bits 12:8 | The current domain |

The other bits read 0, bit 1 among them.

| Status | |
| --- | --- |
| bit 12 | By a supervisor |
| bits 11, 10, 8 | A read, a write, a fetch |
| bits 2:0 | The cause |

It has every access error, a transfer error too, also while the unit is off, and
is 0 after a reset. A misaligned access leaves it alone.

| Cause | | Vector |
| --- | --- | --- |
| 0 | A transfer error | 2 |
| 1 | No region has the address | 14 for a fetch, 15 for data |
| 2 | The region does not permit it | 2 |
| 4 | A user's access to the core's space | 2 |
| 7 | More than one region has the address | 2 |

A fetch with a transfer error in the last word of a region leaves cause 1 there
if no region has the next word, because the fetch ahead was refused; the
exception is still vector 2.

### Regions

| | |
| --- | --- |
| Word 0, bits 31:10 | The base, as far as the size compares it |
| Word 0, bits 9:8 | The size |
| Word 0, bit 7 | Reads 0 |
| Word 0, bits 6:2 | The domain |
| Word 0, bit 0 | Valid |
| Word 1, bit 6 | The core waits for its stores there |
| Word 1, bits 4, 3, 2 | Read, write, execute |

A region compares bits 31:20 of an address with its base, bits 19:12 too if bit
0 of the size is set, and bits 11:10 if bit 1 is. Sizes 0, 1 and 3 are 1 MB, 4 KB
and 1 KB. Size 2 is the 256 pieces of 1 KB in the megabyte whose bits 11:10 are
the base's. The bits of the base that are not compared do not matter.

The permissions are the same for users and supervisors. An address that two
regions have is refused whatever they permit. The core's own space, from
0xFFF00000, has no regions and is for supervisors only.

### What is assumed or missing

Two rules are assumed: that a region with a domain other than 0 applies only
while that is the current one, and that the bus has 29 bits, so that 0x20000000 to
0xFFEFFFFF is in no region.

The count in bits 13:8 of +0x008 is not modelled. The unit's region words come up
random after power-on and are 0 here. An exception whose vector the unit refuses
to read hangs the real core, and here the vector is read unchecked. Whether a
literal's read checks the memory's ECC was not measured.

## The core's space without registers

Past the cache's registers the core's space neither refuses an access nor has
anything there: the lines' state at 0xFFF81000, 0xFFF88000 to 0xFFF8FFFF, and
everything from 0xFFF90000 up. A store has no effect, and a load gives the word
that the bus moved last (2026-11-11, 2026-12-12 and -26).

That word is mostly the instruction word that was fetched last. Counted from the
32-bit word that holds the load:

| Before the load, uncached code | In the first half of its word | In the second half |
| --- | --- | --- |
| single-cycle instructions | +4 | +8 |
| a divide or a long multiply, which gave the fetch time | +8 | +8 |
| an access or a branch not taken, which took the fetch's turn | +4 | +4 |
| two stores in a row | 0 | |

In cached code it is +8, and +4 in the first half right after a store, or after
the second of two accesses. Right after a load it is mostly the word that was
loaded. `last_bus_word.cpp` has the rules in full.

The original simulator, with the same rules, gave the unit's word in 655 of 656
uncached and all 264 cached cases of single instructions and pairs, and in 762
of 900 uncached and 861 of 900 cached random sequences. If the word fetched last
is not in memory, the load gives 0x0F56E00D, which is the model's.

## Bad accesses

The accesses that `BadAccessLog` counts, and what comes of each. An exception is
the hardware's own answer; the other reactions are the model's where no manual
settles it.

| Kind | Reaction | Source |
| --- | --- | --- |
| `Unmapped` | access error | MMC2107 2.3, 19.10; measured |
| `RomWrite` | access error | MMC2107, CMFR |
| `UserToSupervisor` | access error | MMC2107 tables 7-1, 12-1 |
| `RegionStraddle` | made byte by byte | the model's |
| `WiderThanRegister` | a read's other bytes are 0, a write's are dropped | the model's |
| `PastBlock` | the same | the model's |
| `BeyondRegisters` | reads 0, a write is dropped | the model's |

The last three are ambiguous. The MMC2107 has reserved addresses inside a module
read 0 and ignore writes, and unimplemented ones end in a transfer error (Figure
2-2); the MPC5553's manual has a bus error for reserved ones as well (9.3.1).
Which gaps of this chip are which is not known.

Where a device's `Placement::answered` leaves out a part of its window, an access
there is `Unmapped`. The core's space without registers is reported as
`BeyondRegisters`, though a read there gives the bus's last word.
