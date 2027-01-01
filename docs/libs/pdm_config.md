---
title: pdm_config
parent: Libraries
---

# pdm_config

## Overview

A MoTeC PDM's configuration. It reads and writes the `.pdm` files PDM Manager
makes, compiles them to the image that goes into the unit's flash, and packs and
unpacks the copy of the file that is stored behind the image.

It makes PDM Manager's own bytes, both ways: a file it writes is the file PDM
Manager would save, and an image it compiles is the image PDM Manager would
send. It does no I/O; [pdm_protocol](pdm_protocol.html) talks to the unit and
[pdmtool](../tools/pdmtool.html) is the command line over both.

Everything but the stored copy's compression is `constexpr`.

## Public headers

| Header | |
| --- | --- |
| `pdm_config/model.h` | `Configuration` and what is in it, as plain structs. The defaults are PDM Manager's for a new file. |
| `pdm_config/pdm_file.h` | `parse_pdm`, `write_pdm`. Older schema versions are upgraded while reading. |
| `pdm_config/compiler.h` | `compile(configuration)`, giving a `Compiled`. |
| `pdm_config/routines.h` | The HC08 code of each operation. |
| `pdm_config/assembler.h` | The few HC08 instructions those need. |
| `pdm_config/stored_config.h` | `store`, `stored_pdm_file`: the copy of the file behind the image. |
| `pdm_config/image.h` | `split_image` and the lengths: where an image ends and the stored copy begins. |
| `pdm_config/layout.h` | Where things are in the unit's flash, and how many of each it has. |
| `pdm_config/current_cal.h` | The current calibration block. |
| `pdm_config/xml.h`, `decimal.h` | The subset of XML and of number formatting the files use. |
| `pdm_config/error.h` | `ConfigError`, which everything here throws. |

## Using it

```cpp
const pdm_config::Configuration c = pdm_config::parse_pdm(text);
const pdm_config::Compiled compiled = pdm_config::compile(c);
for (const std::string& problem : compiled.problems) { /* refuse it */ }
```

## Behaviour worth knowing

`compile` throws for a configuration PDM Manager would refuse. `problems` lists
what PDM Manager accepts and the PDM cannot do: a value compared as `> 255` is
never true, `<= 255` always is, and a hysteresis with an upper limit of 255
never switches. The image is still PDM Manager's.

A condition that only says "channel = true", with no times and no CAN timeout,
makes no operation. Its name becomes another name for the channel.

A retriggered pulse runs one 20 ms step shorter than a first one. That is what
PDM Manager's code does.

The image is the same for every model, so an image cannot be checked against a
unit by itself. The model is in the stored copy.

The stored copy is compressed with LZMA, bzip2 and PPMd, and the smallest is
kept; all three are read. `Stored::complete` is false when none of them fits in
the space left. The unit works without it, but the file can then not be read
back.

A field is described once, in the `fields()` functions of `pdm_file.h`. The
reader, the writer and the compiler's search for channel references walk them.

Parsing or compiling a file while compiling needs more constant evaluation than
the compilers allow by default; the tests' `CMakeLists.txt` has the limits.

## Tests

Labelled `pdm_config unit`. The reference is PDM Manager itself: 60 images and
stored copies it made, as hashes and as bytes. What the generated code does is
tested in the PDM32 simulator, where `pdm32_test_board` runs every operation on
the emulated processor against a model of it.
