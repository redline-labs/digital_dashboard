---
title: mcore timing
parent: Simulators
nav_order: 5.7
---

# M·CORE timing

## Overview

What an instruction costs on the simulated M·CORE: the cycles of each
operation, what the memory and the cache add, and what an exception's entry
takes. The machine's clock is the sum of these costs, so timers, interrupts and
the devices all follow the model, on every engine alike.

The figures come from an SC560002 running at 80 MHz, whose cycles were counted
by a timer around small programs with the code in RAM and in flash, the cache
off and on, cold and warm. The measurements date from November and December
2026. The model is a set of integer rules that reproduces them, not a pipeline.
Each section says what was measured, what was fitted to averages and what was
chosen because nothing measured it.

The model is `CostModel` in `mcore/cost.h`: `CostConfig` has the figures,
`CostState` the history that the rules look at. The cache's registers are
`CacheController` in `mcore/cache.h`.

## Cached and uncached code

The code is *cached* while the cache is on with at least one way for
instruction fetches, and *uncached* otherwise. The two differ in nearly every
figure, so most rules below are given for each.

Cached, an instruction pays for its fetch only when it is the first from its
16-byte line since the fetch last entered one. A data fill that evicts the line
meanwhile does not make the next instruction pay again.

Uncached, a fetch from the flash goes through the flash's line buffer: 32 bytes,
one buffer for the whole flash, shared by fetches, data reads and the cache's
fills. An access to another line than the one it holds waits 3 cycles more.

"Slot" below is an instruction's place in its line: 0 to 7 in a cache line. The
"half" of a word is the halfword at byte 0 or byte 2 of an aligned word.

## What an operation costs

Cycles with every access hitting. "RM" is the MMC2107 Technical Data, Rev. 2;
"AN2220" is the Freescale application note, used here for the exceptions; "GDB"
is GDB's M·CORE simulator. They were the starting point, and the unit decided.

| Operation | Cycles | Source | Confidence |
| --- | --- | --- | --- |
| arithmetic, logic, shifts by any count, moves, compares, bit operations, `ff1`, `brev`, `xtrb`, the conditional operations, `idly4` | 1 | measured | high |
| `bt`, `bf` not taken | 1; uncached 1 more at byte 14 of a flash line | measured | high |
| `bt`, `bf` taken | 2; uncached as `br`, and 2 more from code in RAM | measured | high |
| `br`, `bsr` | 2; uncached 4, and more by place and target | measured | high |
| `jmp`, `jsr` | 2; uncached what `br` costs to the register's target | measured | high |
| `rte`, `rfi` | 2; uncached 4 | measured in round trips | medium |
| `jmpi`, `jsri` | 3 and the literal's wait; uncached 2 more | measured (`jsri` 3 and 6) | high |
| `lrw`, `ld`, `st` of any width | 2 and the access's wait; uncached 3 | measured | high |
| `ldm`, `stm`, `ldq`, `stq` of N words | 1 + N; uncached 1 + 2N, and 1 more in a word's second half | measured | medium |
| `mult` | 1, or 2 with ry outside -0x8000 to 0x7FFF, whatever rx | measured, with the boundaries | high |
| `mulsh` | 1 for every operand, and for a use of its result right after | measured | high |
| `divu` | 4 if the divisor has more bits, else 5 + nlz(r1) - nlz(rx), up to 36 | measured to the cycle; GDB | high |
| `divs` | 5 if the divisor has more bits, else 6 + nlz\|r1\| - nlz\|rx\|, and 1 more for a negative quotient, up to 38 | measured to the cycle, 0x80000000 / ±1 included | high |
| `mfcr`, `mtcr`, `psrset`, `psrclr`, `sync`, `stop`, `wait`, `doze` | 1; an `mtcr` of the PSR or the FPSR 2 | measured; GDB | high |
| `trap`, `bkpt` | 1 and the exception's entry | measured in round trips | medium |
| `loopt` | 1 and the entry of the illegal instruction exception | measured | high |

`loopt` is in the M·CORE manual, but this core traps it: vector 4, with the EPC
at the `loopt`.

An `mtcr` of the PSR (cr0) or the FPSR (cr3) costs its second cycle whatever the
value, cached or not. Sixteen back to back took 2.19 cycles each cached and 2.44
uncached, which is 3 to 7 cycles in 16 over the model. SS0 and the EPC took
1.00, and the other registers are taken to be like them.

There are no stalls for the use of a result: a load and an instruction that uses
it cost what a load and an independent one do. The exceptions are the uncached
address interlock and a literal that misses, both below.

A register list's extra cycle in an uncached word's second half is half a cycle
per instruction in code that alternates the halves (2N + 1.5 in a run). Which
half pays it is chosen.

A multiply's or divide's extra cycles overlap the next line's fetch. Uncached,
they do in the second half of a flash line, from byte 8 of it on. Cached, the
second cycle of a `mult` in the last slot of a line overlaps the next line's
fill if that line starts another flash line (`mult_fill_overlap_from`). The unit
showed this for one fill in two; that it is the second of a flash line's two
halves is chosen.

## Memory

| Access | Uncached code | Cached code |
| --- | --- | --- |
| RAM, data | 3 | 2 for a hit; a miss adds its fill |
| flash, data | 3, and 3 more for another flash line | as the RAM, and 3 more for a fill from another flash line |
| peripheral read, 0xC00000 to 0xFFFFFF | 5 | 5, or 6 right after a read that did not pay the sixth |
| peripheral write | 5 | 3, or 2 as the store of a read-modify-write |
| FlexCAN message buffer read, QSPI RAM access | 6 | 1 more than the above |
| core space, 0xFFF00000 up | 2 | 2 |
| the cache's registers, read | 3 | 2, or 3 right after one that cost 2 |

These hold for every module and width that was measured. A
FlexCAN's buffers start at offset 0x80; its registers below that, and writes to
the buffers, cost what any peripheral does. The QSPI's RAMs (0xDB0400 to
0xDB04FF) cost the extra cycle both ways. Measured uncached: mailbox read 6,
write 5, QSPI RAM 6; cached: 6.3, 2.75 and 3.75.

The core space was measured for reads and is chosen for writes. The cache's
registers were measured on the control word, and the arrays are chosen to be the
same.

### Cached accesses in a row

Two loads or stores of the cached memory right after each other share a cycle,
whether they hit or miss: a run of loads costs 2, 1, 2, 1, or 1.5 each. An `lrw`
is the other way round: 1 alone, and 2 right after an `lrw` that cost 1. An
`lrw` and a load or store do not pair with each other.

A peripheral read owes a cycle of recovery. The next peripheral read pays it if
it follows right away (5, 6, 5, 6), and so does an `lrw` in its place. A load or
store of the RAM there does not, and a read a few instructions after an `lrw`
pays nothing of its own. Measured: 5.5 a read back to back, 5.0 with one to
three instructions between, and 0.94 more for the `lrw`.

A cached peripheral write within two instructions of a peripheral read, with no
data access between, costs a cycle less. A register's read-modify-write is
5 + 1 + 2.

### With the MPU on

The MPU costs cached code something at the peripherals, and nothing in the RAM,
the flash or the core's space. Uncached code pays nothing for it.

| Cached peripheral access | Cycles |
| --- | --- |
| a read alone | 5 |
| a write alone, or the write of a read-modify-write | 6, 5 |
| in a run, within two instructions of another | 4, or 5 after one that cost 4 |

Runs of reads cost 5, 4, 5, 4 and runs of writes 6, 5, 4, 5. The single accesses
were measured within 0.25 cycles; runs of 32 reads and of 32 writes took 174 and
179 cycles on the unit, and 178 and 184 in the model.

## Uncached: branches

A taken change of flow costs 2 cycles on top of its base. `bt`, `bf`, `br`,
`bsr`, `jmp` and `jsr`, right after an instruction that ran in sequence, add
more by where they are and where they go:

| Where | More |
| --- | --- |
| the target's address has bit 1 set | 1 |
| the branch's own address has bit 1 set | -1 |
| a `bt` or `bf` of code in RAM | 2 |
| in the last word of a flash line, to a target outside the next line | 3 |
| the same, to a target in its own line | 6 |

For `jmpi`, `jsri`, `rte` and `rfi` the model charges the 2 alone: the target's
alignment and the line's last word were not separated for them.

### Folding

A loop's taken `bt`, `bf` or `br` back to an earlier instruction *folds*: it
costs next to nothing. The whole loop from its target must have run in sequence,
up to 255 instructions, and at least 3 instructions in sequence must come before
the branch (4 for a cached `br`). Uncached code in the flash folds only if it
goes back less than 34 bytes. A chain of backward branches to different targets
does not fold, nor does a loop with a taken branch inside it.

| Folded branch | Cycles |
| --- | --- |
| cached | 0 |
| uncached `bt`, `bf` | 1 in its word's second half, and 1 more to a target with bit 1 set |
| uncached `br` | 1, and 1 more in its word's second half, 2 there with fewer than four instructions before it |

A folded uncached loop over two flash lines keeps both in the fetch's queue and
reads neither again. It does not if it accesses data and more than its closing
branch lies in the second line: each pass then reads both, 6 cycles more.

An uncached loop that does not fold, with its branch going back from one flash
line into the first half of the line before, costs 2 less, and 4 less with the
branch in its word's first half. It never costs less than the branch's base,
which leaves the model about a cycle a pass over the unit in that half. Loops of
34 bytes took 17.00 cycles a pass for 17 instructions; from 36 to 48 bytes they
took their instructions and 6.7, or 5.75.

An `rte` or `rfi` whose handler ran straight through, with no taken change of
flow, resumes the interrupted sequence with the handler's instructions counted
in it, so that an interrupted loop still folds. This holds for cached code and
for uncached code in RAM. Uncached code in the flash has lost its lines from the
fetch's queue by then.

## Uncached: code in the flash that reads the flash

A data read from the flash takes the line buffer away from the code, and the
next fetch reads the code's line again. Several things change that:

- A second read right after the first hides that reread and its own cycle, so a
  run costs 5 a read (4.98 measured).
- A read at byte 22 or 24 of its line (an `lrw` at 24 or 26) causes no reread:
  the fetch's queue holds the rest of the line. It does if the run then branches
  back within the line.
- A read in the line's last word costs 3 more.
- A taken change of flow right after the read does not wait for the reread. In
  the line's last word, to the next line, it pays the 3 cycles all the same.

### Literals close together

An `lrw` soon after another from the same flash line is cheaper, if every
instruction from the access before the first ran in sequence:

| Sequence | Saving |
| --- | --- |
| `lrw`, an independent data access, `lrw` | 5, or 3 if the first `lrw` ended such a triple too |
| two `lrw` in a row, not in a longer run | 2, or 3 with an `lrw` three instructions after the second and none two after |

An access is independent if no `lrw` or load in the three instructions before it
wrote its base register. With an ALU instruction between, nothing is saved, and
how far away the literal lies does not matter. The unit took 5.6 cycles for a
triple alone, 5.0 with an independent access after it and 3 in a chain; for a
pair it saved 1.8 to 2.0, and 3 in the last case. 64 cases support this.

### The address interlock

A load of the RAM in the second half of its word waits 2 cycles if the ALU
instruction in the word's first half has just written its base register. The
next instruction must be in the same flash line, since that line's read would
otherwise hide the wait. Nothing waits across two words, after an `lrw`, or for
a register that no instruction before wrote. A store was measured at about half
a cycle, and the model charges none.

## The cache

16 KiB in 4 ways of 256 sets of 16-byte lines, over the flash and the RAM from
0x400000 to 0x40FFFF. It writes through, and a store that misses allocates
nothing. The peripherals and the core's space are never cached.

| Address | Register |
| --- | --- |
| 0xFFF80000 | CORE_RAM_CONTROL, repeated over 4 KB |
| 0xFFF81000 | the state of the lines: a write has no effect, a read gives the bus's last word |
| 0xFFF82000 | tags (CORE_RAM_ARRAY0), a word at set * 4 + way: address bits 31:10, and bit 0 for valid. Again at 0xFFF83000 |
| 0xFFF84000 | data (CORE_RAM_ARRAY1), at way * 0x1000 + set * 16 |

| CORE_RAM_CONTROL | |
| --- | --- |
| bit 0 | the cache is on |
| bit 1 | written 1: invalidates every line; reads 0 |
| bit 2 | clear: a cached data access costs a cycle more |
| bit 5 | kept; no effect was found |
| bits 11:8 | the ways that fetches may use |
| bits 15:12 | the ways that data may use |
| bit 30 | reads 1 |

One round-robin pointer serves the whole cache. A fill takes the first way at or
after it that its kind may use, and the pointer goes to the way after that.
Every fill moves it: data or instruction, any set, flash or RAM. Hits, stores,
peripheral and core-space accesses do not. An invalid way gets no preference,
and neither the invalidate strobe nor turning the cache off resets the pointer.

Tags and data read and write as plain memory through their registers, whatever
the cache is doing. A line written there gives its bytes to a cached read while
its tag is valid.

Whether a way that is disabled for data answers a data read that hits an
instruction line in it was not measured; the model says that it misses.

## Cached: instruction fills

| The line's first instruction | Cycles more |
| --- | --- |
| after one in sequence that accessed no data | 1: the line streams in |
| after a data access in slot 7 of the line before | 2, and 3 for another flash line |
| after one in slot 6, 5 or 4 | 1, 2 or 3 more than that |
| the target of a taken change of flow | 4, and its wait for the bus (below) |

Straight code cold costs 1.125 an instruction. An `lrw` counts as one slot
earlier than a load, because its read leaves the bus a cycle sooner.

**The fill keeps the bus.** For 3 instructions, the one that missed included, or
4 after a jump, a data access waits for it: 3 (or 4) less the number of
instructions since. The next line's fill in sequence waits that much less after
a data access, because the two overlap. The model charges the wait together with
the fill, for the line's instructions up to its first change of flow. The unit's
own averages are 2.5, 1.5, 1.0 and 0.5.

### A branch's wait for the bus

The target of a taken change of flow waits for what the line it leaves still has
the bus for. This is for code in the flash; code in RAM showed no such wait.

The line's own fill holds the bus for 3 cycles after its first instruction. That
is so after a jump's target, and in a line entered in sequence, which starts
with what the line before left of its prefetch instead if there is any.

Once the run reaches byte 10 of its line, the fetch asks for the next line if no
way holds it. That takes 6 cycles, and 3 more if the next line is in another
flash line than the code and the target. It starts k - 1 instructions after the
line's first, k being the instructions before byte 10, or when the line's own
fill ends, whichever is later.

The wait is what is left of that, less the instructions before the change of
flow and the fill's own busy wait. On the unit, cold less warm, n instructions
after the line's first:

| The branch | Cycles |
| --- | --- |
| before byte 10 | 4.25 + 3 - n |
| from byte 10 on | 4.25 + max(3, k - 1) + 6 - n |
| the same, to another flash line | 3 more |

Measured examples run from 4.25 for a branch late enough to 12.5 for one in the
line's last words. There are four special cases:

- A branch to the next line itself does not wait for its prefetch.
- A target that the cache holds in another line waits only for a prefetch that
  this line started.
- A target in the branch's own line waits at least 2 when the line was entered
  in sequence and the branch is before byte 10.
- A change of flow that is not taken waits for nothing, and drops what was due.

### The prefetched line

The prefetch also puts the next line in the cache. It does so when the fetch
filled the present line itself and has read that line's last word: the run
reached byte 10 in sequence, or an instruction at byte 12 or 14. The line is
placed as the fetch moves to another one, whether or not the run ever goes
there, and it moves the round robin. A data access after that read cancels it.

The first fetch from a prefetched line still pays for a fill. The rule therefore
decides which lines later fills evict, not what its own line costs. Charging
that fetch as a hit made a longer program 15 to 20 µs too early.

## Cached: data fills

A load that misses waits by the data access before it and by how many
instructions ago that was. "After a branch" is any access beyond a taken change
of flow.

| The access before | 1 | 2 | 3 | 4 or more | after a branch |
| --- | --- | --- | --- | --- | --- |
| another miss | 5 | 3 | 3 | 2 | 4 |
| a hit in another line | 5 | 4 | 3 | 3 | 3 |
| a store to another line | 6 | 3 | 3 | 3 | 3 |
| a hit or store in the line just filled | 4 | 3 | 3 | 2 | 2 |

These integers are fitted to averages, within 1.5 % of the cases that isolate
them. The unit's own figures at 1, 2 and 4 instructions:

| The access before | 1 | 2 | 4 |
| --- | --- | --- | --- |
| another miss | 4.5 | 3.5 | 3.0 |
| a hit in another line | 4.9 | 4.1 | 3.2 |
| a hit in the line just filled | 4.2 | 3.2 | 2.2 |
| a store | 5.9 | 3.2 | 3.1 |
| an `lrw` | 4.0 | 4.0 | 4.0 |

A literal that hits (`lrw`, `jmpi`, `jsri`) is not such an access, and leaves
the history as it was.

Four more rules apply to data:

- A miss in the line that the last instruction fill brought, with no taken
  change of flow since, waits 4 after another miss and 2 otherwise, whatever the
  table says.
- A store costs nothing more, hit or miss, but waits 2 for the rest of a data
  fill within three instructions of it.
- An `lrw` that misses, with its literal in another flash line than the code,
  costs 2 more if the next instruction uses the register.
- A fill from a flash line that the line buffer does not hold adds 3.

## Exceptions

Entering one costs 5 cycles and the read of its vector (AN2220), and:

| | More |
| --- | --- |
| an interrupt | 1, for the controller's clock (RM 7.8.2) |
| cached code | 1 |
| an interrupt, uncached | 2 |
| a handler that starts with `jmp` or `jsr`, cached | -1 |
| the same, uncached | -2 |

The unit gives round trips, entry and return together:

| Round trip | Unit | Model |
| --- | --- | --- |
| trap, cached | 8.9 | 9.0 |
| trap, uncached | 10.9 | 11.0 |
| fast interrupt, cached | 8.0 | 8.0 |
| fast interrupt, uncached | 12.8 | 12.9 |

The saving for a jump was measured on traps, as 1.2 to 1.5 cached and 2
uncached. An `rfi` after a write of the FPSR takes the unit about a cycle more,
which the model does not have.

Interrupts are taken between instructions. That is also what the core does while
PSR.IC is clear: a long instruction completes first (AN2220). The unit takes no
interrupt in the four instructions after an `idly4`. When a request reaches the
core after a store to the interrupt controller, or after an instruction that
enables interrupts, is the machine's and the controller's part.

## How close it is

The rules were fitted on small cases that each change one thing. The model they
came from was replayed against 3,037 points of the unit's core, cold and warm:

| | Points | Within 1 % | 3 % | 5 % | 10 % | Median error | Worst |
| --- | --- | --- | --- | --- | --- | --- | --- |
| cache off | 1,648 | 71.5 % | 89.8 % | 96.2 % | 99.3 % | 0.33 % | 16.8 % |
| cache on | 1,389 | 67.0 % | 88.6 % | 95.5 % | 98.8 % | 0.37 % | 30.0 % |

The worst with the cache on is the first fetch from a prefetched line: 13 cycles
for the unit's 10. Each point was held to the larger of 8 cycles and 3 %, or,
for 441 of them, to its own known error.

As a check that nothing was fitted to, the frames of a real program on the unit
were compared stamp by stamp. Every stamp was within 5.5 µs, the one at 8.46 ms
3 µs late. A step that runs close to a deadline missed it in 282 to 300 frames
of 300 on the unit, by variant of the program, and in 281 to 300 in the model,
at most 10 frames apart.

{: .note }
That replay needs programs and recordings that are not in this tree. What is
here pins the rules' figures, not the comparison with the unit. The comparison
was last made with the model that this one was ported from; the port has the
same figures.

## What is not modelled

Nothing is charged for contention between the fetch and the data of uncached
code in RAM, or for waking from `wait`, `doze` or `stop`.

Where the unit is known to differ, as the model's error against it:

| Case | Error |
| --- | --- |
| uncached peripheral reads two to four instructions apart: 5.58 on the unit, 5 here | -5 % |
| uncached flash reads in a run, at the loop's re-entry | +7 to +9 % |
| an uncached folded loop over two lines: 0.2 a pass less here | -4 % |
| uncached byte copies, an `stb` right after the `ldb` of its register | -3.6 % |
| an uncached interpreter-like loop with a flash table and divides | -6 % |
| an uncached `lrw` after another whose literal is in another line: 1.5 less on the unit | +14 % |
| a load that ends a word and an `lrw` that starts the next, uncached: 1.1 to 1.5 more on the unit | -3 to -5 % |
| a load or store before an uncached `lrw` in its word's first half, which hides the reread | +5.5 to +6.3 % |
| an uncached `lrw` in slot 3 after a jump | +14 % |
| an uncached RAM load in slot 1 of a cold line: 2 a line less on the unit | +17 % |
| a flash line not touched before, in uncached reads 64 bytes apart: the unit seems to prefetch | -5 % |
| cached fills in code with a data access in most slots: 5.7 a line on the unit, 3.5 to 6.5 here | to -12 % |
| accesses in the first slots after a cached jump: 2, 1, 1, 0 on the unit, 4, 3, 2, 1 here | +6 % |
| a RAM miss in slots 0 to 2 of a line just filled: a flat 5.5 on the unit, the busy wait by slot here | +16 % |
| an `lrw`'s miss right after an `lrw`'s hit | +8 to +13 % |
| a load after two `lrw`, cached: 0.4 less on the unit | +10 % |
| an `lrw` in slot 4 beside other late accesses in its line, cached | -6 % |
| literals in a pool line that no fetch reads, cached | -5 to +11 % |
| a load after a branch not taken in a line being filled, cached | -7 % |
| a branch taken within its line from byte 10 on, cached: 5.3 a line on the unit, 6.5 or 3 here | -6 % |
| a branch before byte 10 with three instructions before it, cached: 1.25 still to wait on the unit | -4 % |
| a cached target waiting for the prefetch that brought its branch's line: none here | -5 % |
| a register's target, whose prefetch is taken as in the next flash line | -7 % |
| lines filled by code in RAM | +6 % |
| sixteen `mtcr`, each before a peripheral read, cached cold | to -17 % |
| `rfi` right after a write of the FPSR, cached | -13 % |
| forced interrupts and the `mtcr` beside a peripheral access, uncached | -5 to +6 % |

Longer routines, run as copies with their devices replaced by RAM, came out
1 to 4 % short uncached and within 5 % cached. Cold, the unit takes about 2.5
cycles more for each data fill from RAM, for a reason that was not found.

Three simpler rules were tried and dropped: giving a miss in a fresh line its
busy wait back (the longer routines came out 3 to 8 % short), a longer busy wait
of 5 after a jump, and an extra wait for cached targets on the prefetch that
brought the branch's line. Each mended its own cases and put others out. So did
keeping the cache's port busy for the rest of a data fill, and a loop buffer
that an uncached flash read flushes.

## Changing a figure

`MachineConfig::cost` is the `CostConfig` that a machine starts with.
`one_clock_memory()` is the one for programs with no memory map: every address
answers in one clock and there is no cache.

The JIT sums the fixed part of a block's cost from the model when it translates,
and relies on `CostModel::bound` never being below what an instruction takes. A
new rule that adds cycles has to be in the bound too.

## Tests

| Target | |
| --- | --- |
| `mcore_test_cost` | The uncached figures, by operation, operand, memory and place; the exceptions' entry; the bound against what random instructions cost; a loop on every engine, stopped at each cycle. |
| `mcore_test_cache` | The control word, fills, the round robin, the tags and data through their registers; each cached rule above; a cached loop on every engine, stopped at each cycle, for four control words. |
| `mcore_test_block_engine` | Code that changes after an engine has kept it, and runs that end inside a block. |
