---
title: text_parse
parent: Libraries
---

# text_parse

## Overview

The layer under a hand-written parser for a small text format: character tests,
lines with their numbers, unsigned integers, diagnostics, and a sorted map.
There is no grammar in it and no combinators. A format's own parser is ordinary
code that calls these.

All of it is `constexpr`, which is the reason it exists. A file pulled in with
`#embed` can be parsed by the compiler, and a mistake in it becomes a build
error with a line number. [canopen](canopen.html) reads EDS files this way.

## Public headers

| Header | |
| --- | --- |
| `text_parse/chars.h` | `trim`, `iequals`, `istarts_with`, and character tests that ignore the locale. |
| `text_parse/number.h` | `parse_unsigned`: all of a string as a number, or `nullopt`. |
| `text_parse/lines.h` | `LineReader`: LF or CRLF, numbered from 1, bytes not interpreted. |
| `text_parse/message.h` | `message(...)` and `Hex`: building text where `fmt` cannot run. |
| `text_parse/diagnostic.h` | `Diagnostic`, `Severity`, `to_string`, and `StaticMessage`, which a `static_assert` can print. |
| `text_parse/flat_map.h` | `FlatMap`, the used part of `std::map` over a sorted vector, array or span. |

## Behaviour worth knowing

A `std::string` or `std::vector` made during constant evaluation cannot outlive
it. Parse into them, then copy the result into arrays; `canopen/embedded_eds.h`
shows the shape. Text can stay a `std::string_view` into the embedded file.

`FlatMap::operator[]` moves elements when it inserts, so a reference into the
map does not survive the next insertion. `std::map`'s does.

Linking `text_parse` raises the compiler's constant-evaluation limits. Clang's
default runs out at an EDS of about 15 KB.

GCC 15 rejects a `const std::string` local that is short enough to be stored in
place in a constant expression. Leave the `const` off.

## Tests

`text_parse_test_primitives`, labelled `text_parse unit`. Each check runs in a
`static_assert` and again at run time, because the standard library takes
different paths in the two.
