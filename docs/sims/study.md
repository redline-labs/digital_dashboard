---
title: sim study
parent: Simulators
nav_order: 3.5
---

# sim study

## Overview

`sim study BOARD` shows a board's firmware as C and keeps what is found out about
it: names, types, prototypes, comments. It is made for an agent, which works
through the firmware with the MCP `re_*` tools; every method is on the command
line too.

The C comes from Ghidra's decompiler, built in with one bug fixed. What the
instructions mean comes from the simulator's own definitions ([c166](c166.html),
[avr](avr.html), [hc08](hc08.html), [hcs12](hcs12.html), [e200](e200.html),
[armv7](armv7.html), [mcore](mcore.html)), so there is no Ghidra processor module, no SLEIGH and no project. Nothing runs
here, but what the firmware did in the board's simulator can be [recorded and
shown beside it](#what-the-simulator-saw).

Every board has it: [blackbox](blackbox.html), whose examples are used here,
[grayhill3k](grayhill3k.html), [m150](m150.html), [pdm32](pdm32.html),
[racegrade_tc8](racegrade_tc8.html), [mk60e5](mk60e5.html) and [bd992](bd992.html).

## Running it

```bash
sim=build/sims/app/sim
study="$sim study blackbox --dump /path/to/dump"

$study                       # the methods
$study worklist              # what is left to find out
$study function C00200       # a function as C; --json for the rest
$study xrefs '{"at": "C85C", "limit": 20}'
```

After the method comes its parameters as JSON, or one word: what to look at, or
for.

| Option | Meaning |
|---|---|
| `--store FILE` | Where the annotations are kept, below. |
| `--mcp[=SOCKET]` | Answers the same methods on a control socket until it is stopped. |
| `--json` | `function` prints everything it knows, not only the C. |

## From an agent

```
app_launch(app="blackbox_study")
```

| Tool | Method | |
|---|---|---|
| `re_worklist` | `worklist` | Functions without a name, a prototype or a confirmation, or data without a name or a type, the most used first; or `problems`, the decompiler's warnings and the names that found no place; or `never_ran`. |
| `re_function` | `function` | The C, what is said of the function and on what evidence, what it calls and who calls it, its data, its local variables, and its instructions if asked. |
| `re_annotate` | `annotate` | A batch of edits, below. |
| `re_undo`, `re_history` | `undo`, `history` | Taking a change back; who said what, when and why, of everything or of one thing. |
| `re_search` | `search` | In names, types, comments and evidence, or in the C of every function. |
| `re_xrefs` | `xrefs` | Every call, read, write and use of an address, by instruction. |
| `re_runs` | `runs`, `runs.add`, `runs.remove` | What was recorded in the simulator, below. |
| `re_types`, `re_status` | `types`, `status` | The structs and enums and what is of them; how far it is. |
| `re_debug` | `symbols` | The names and the C, for the simulator's debugger, below. |
| `app_call` | `export`, `import` | Files, below. |

A place is given as an address in hex, a name, or what the C calls something
without a name (`func_0x00c00200`, `uRam0000c85c`).

## Annotating

An edit names a kind of thing, where it is, and what to say of it:

| Kind | `at` | Fields |
|---|---|---|
| `function` | address or name | `name`, `prototype`, `comment` |
| `data` | address or name | `name`, `type`, `comment`, `volatile` |
| `type` | the name it defines | `definition`, `comment` |
| `local` | its name in the C, with `function` | `name`, `type` |
| `comment` | an instruction, with `function` | `text` |
| `switch` | the jump, with `function` | `targets`, when the decompiler cannot find the table |

```json
{"author": "me", "reason": "the ADC driver", "edits": [
  {"kind": "type", "at": "reading_t", "definition": "struct reading_t { uint16_t raw; uint16_t mv; };"},
  {"kind": "data", "at": "C85C", "name": "supply", "type": "reading_t"},
  {"kind": "function", "at": "C01020", "name": "to_mv", "prototype": "uint16_t to_mv(uint16_t raw)",
   "status": "confirmed", "evidence": "follows the pin in the simulator"}]}
```

- **All or nothing.** A batch is tried on the decompiler before it is kept. A type
  that does not parse, or data that overlaps other data, refuses the whole batch
  and says which edit it was.
- **Inferred or confirmed.** What is read out of the code is `inferred`, the
  default. `confirmed` needs `evidence`, and is not changed again without
  `replace_confirmed`. Repeating a confirmed value leaves it confirmed.
- **Undo** puts back what a change replaced, as a change of its own. It refuses if
  something else has been put there since.
- **Local variables** are found again by where the decompiler keeps them. A new
  prototype can move that. One that is not found is kept and reported as
  `not_found`, and listed under `problems`. Parameters are named by the prototype.

Types are `uint8_t` to `int64_t`, `float`, and what `type` edits define. Structs
may point to themselves and to each other.

Mark a word that an interrupt handler changes as `volatile`. Without it, a loop
that waits for one is taken to be endless, and what follows it is left out.

Functions that never return, such as the handler of a failed assertion, are found
from the code of all of them together, and what stands behind a call of one is not
part of the caller. There is nothing to annotate for that.

A prototype can start with the name of a calling convention, where a compiler's
run-time library has its own: `library float subtract(float a, float b)`.

A linker that saves space can take code that several functions share out of them and
have it once, as a routine that works on the stack of whichever calls it. The C of
those functions is then wrong in ways that do not show: a loop whose counter only the
routine changes seems not to count. Say `inline void next_channel(void)` of the routine,
and its code stands in place of each call. It has to have one way through it, though it
may call others. If it branches, every function that calls it has that as its error in
`problems`.

## What the simulator saw

Code does not say which of its functions ever run, nor where a pointer goes. The
simulator does. Record it doing one thing, and add the recording under a name for
that thing:

```bash
$sim run blackbox --dump /path/to/dump --seconds 5 --profile idle.profile
$study runs.add '{"name": "idle", "path": "idle.profile"}'
```

An agent has `sim_profile` (`start`, `stop`, `save`) for a simulator that is being
served, and `re_runs`. From then on:

| Method | Shows |
|---|---|
| `function` | `runs`: the recordings it ran in, how often, the instructions that never ran, the conditional jumps that only went one way. In `data`, `seen` beside `use`: a place with `seen` alone was reached through a pointer. |
| `xrefs` | `seen`: how often each use was seen. Uses through a pointer, and what the hardware copied (the C166's PEC), are listed too. |
| `worklist` | `never_ran`: the functions that no recording reached. In `problems`, jumps that went where the C has none. |
| `runs` | The recordings; with `only_in`, the functions that ran in that one and no other. |

Record one thing at a time. `only_in` then leads straight to the code behind a
message, an input or a fault. What never ran is not dead: nobody has done what it
is for.

The Black Box, the TC8 and the MK60E5 can be recorded for this. The
cores of the keypad, the M150 and the PDM32 have no recorder, and what the BD992's `sim_profile` saves is
[another format](index.html), for disassemblers.

Variables on the stack are not recorded. Recordings are kept beside
the annotations, in `BOARD-HASH.runs`; they can be made again, so there is no undo.
One of another firmware is refused.

## Debugging by the C

`symbols` writes a file for the simulator's debugger: the names, and the C with
which instructions belong to which line and where each variable is while they run.
The simulator reads it at the start, or while it is being served:

```bash
$study symbols blackbox.json
$sim serve blackbox --dump /path/to/dump --symbols blackbox.json
```

An agent with both apps running calls `re_debug`, and calls it again after
annotating. A file made from another firmware is refused.

| Tool | Method | |
|---|---|---|
| `sim_break` | `break` | `{function: "control:47"}` stops at a line. One without code of its own is the next that has some; the answer says which. A condition can name variables: `loop->gain > 0 && error < -5`. |
| `sim_step` | `step` | `{lines: true}` goes to the next line, into the functions it calls; with `over`, past them. Interrupts run to their return. A breakpoint on the way stops it. |
| `sim_source` | `source` | A function's C with line numbers and the current line marked. |
| `sim_locals` | `locals` | The current function's variables. |
| `sim_print` | `print` | Any variable, as in C: `state.fan.target`, `readings[3]`, `*loop`. Structs whole, enums and flags by name, pointers with what they point to. |

The same names work in `read`, `write`, `watch` and the values a breakpoint
records.

The C is the decompiler's, and the code was compiled from another. That shows in
three ways:

- **A variable can be `unavailable`.** The code did not keep it: it was in a
  register that is used for something else by now, or it was never in one. It is
  said to be unavailable, and never guessed.
- **A global variable reads as memory has it.** Code that works on one in a
  register stores it once, at the end. Until then the lines before seem not to have
  changed it.
- **A line can be missed.** Where two branches end alike, the C can have those
  instructions once, after both; stepping through the other branch passes that line
  by.

`[k]` counts elements of the variable's type once the C is loaded. For a symbol
without a type it counts bytes, as before.

## Where it is kept

In an SQLite file for each firmware, named by the board and a hash of its code:
`annotations/BOARD-HASH.db` in the user's data directory
(`$REDLINE_DATA_DIR`, or `~/.local/share/redline`). It is never in the repository:
what is said about a vendor's firmware belongs with that firmware. A file is
refused for any other firmware than its own. Several processes can use one file
at once.

`export` writes everything but the history as text, one line of JSON for each
thing, in order, to keep under version control and to merge. `import` reads that as
one change.

`symbols` writes the names and the C for the simulator's debugger, below.

## Behaviour worth knowing

A function's C depends on the firmware and the annotations, not on what was
decompiled before it. Recordings are shown beside the C and do not change it.

`xrefs` names the instruction that does it. Where only the decompiler worked out
what a pointer points to, it can name a later one, where the value is used; a
recording then lists the right one beside it, as `through` a pointer.

A function without a prototype is taken to have the parameters that its code
uses, and so are its callers' calls to it. That is a guess, and it is not made for
a function with a decompiler warning, which may not have been seen whole: there,
what a caller passes is what the caller's own code shows. A prototype settles it.

What a register holds after a call is worked out the same way. One that the
function, and everything it calls, leaves alone still holds its value; after a
call through a pointer, or of a function with a warning, nothing is assumed.

A number is an address only where its type says so. -400 is also where a register
of the C166 is, and the C shows the number.

A table is reached by adding an index to a number, and is shown as `name[i]` once
something is declared at that number, or for a struct or an array, inside it. On
the keypad, whose RAM is at known addresses, one that nobody has declared has a
made-up name there, and `xrefs` finds its uses.

On an AVR, the data space starts at `800000`, as in its ELF files: the variable at
275h is `800275`, and 275h alone is in the flash. The chip's registers have the
names from its manual until they are given others. A pointer into the flash
looks like any other pointer, so the debugger follows it into the data space.

On an HC08, page zero has the chip's registers and the compiler's own scratch
places. A small constant there is more likely a number, so no table is looked for
below 100h.

On an HCS12 the last argument is in a register and the others are on the stack in
front of it; a prototype has them in the order of the source. Calls of the
library's long comparisons, shifts and `switch` show as those
([hcs12](hcs12.html#the-decompilers-half)).

Functions are found from the vector table, from calls, and from the annotations. One
that is only called through a pointer has to be annotated to be seen, or recorded
while it is called.

A jump to a function is shown as a call to it, and the end of the function that
jumps: compilers write a last call that way. Until something else shows that a
function starts there, its code is shown as part of whatever jumps to it.

The first question that needs every function (`worklist`, `xrefs`, who calls
what) decompiles them all. That takes a few seconds for the smaller boards. The
BD992 has 35,000, and takes a minute and a half on 128 threads at best, or
several minutes on a busy machine. Run
`sim study bd992 --timg FILE status` once before giving it to an agent, whose
calls wait three minutes at most.

After an annotation only the functions that it can matter to are decompiled
again. A comment costs nothing and the name of a function next to nothing; a
type for data costs the functions that use it, and a prototype those that call
the function and what follows from them: up to a minute for the BD992's most used.
Declaring something `volatile`, or no longer, does all of them again.

What was found is kept beside the annotations when it took more than two seconds,
in a file ending in `.found`, and the next start reads it: a fraction of a second
for the BD992. It is only good for the build of `sim` that wrote it. Any other
ignores it and starts over, so it can be deleted at any time.

Where a function reaches an instruction that is not described, the C says
`halt_unimplemented()`.

## Tests

| Target | Proves |
| --- | --- |
| `sim_annotations_test_store` | Changes, undo, refusals, text in and out, damaged and foreign files. |
| `sim_common_test_profile` | A recording as text and back, and what is not one. |
| `sim_study_test_study` | Every method over a small program assembled in the test, what a register holds after a call, and jumps to a function that is found later. |
| `sim_study_test_incremental` | Random annotations of random programs, one after another, give what a study that starts with all of them gives; also after a restart from the kept file. |
| `sim_study_test_findings` | The kept file as written and read, and that a damaged one or another build's is ignored. |
| `c166_test_decompile` | The decompiler with types, prototypes, conventions, expected parameters, registers a call leaves alone and known page pointers applied. |
| `avr_test_decompile` | The same over the AVR and avr-gcc's convention, and tables by their names. |
| `hcs12_test_decompile` | The same over the CPU12 and CodeWarrior's convention, its library's routines, and `switch` tables. |
| `e200_test_decompile` | The same over the e200 and the embedded PowerPC convention, structs that point to each other, jumps to functions, and handlers found from the vectors. |
| `tests/test_re_tools.py` in `tools/mcp_dashboard` | The MCP tools on a real firmware, where one is present, and both boards debugged by their C. |
