---
title: crc
parent: Libraries
---

# crc

## Overview

Cyclic redundancy checks over bytes. Each is a `Profile`: the polynomial, the
initial value, the bit order, the final XOR, and the value it must give for the
ASCII digits `123456789`. Header-only and `constexpr`.

CAN's own CRCs run over single bits and are not here.

## Public headers

| Header | |
| --- | --- |
| `crc/crc.h` | `Profile`, the profiles, and `compute<profile>(bytes)`. |

## Using it

```cpp
const uint16_t sum = crc::compute<crc::kCrc16CcittFalse>(bytes);
```

| Profile | Catalogue name | Used by |
|---|---|---|
| `kCrc16CcittFalse` | CRC-16/IBM-3740 | The MoTeC PDM's flash blocks, the MoTeC UTC and its gateways |
| `kCrc32` | CRC-32/ISO-HDLC | MCAP recordings, the Zynq's Ethernet |

To add one, add its `Profile` and put its name in the list after them. It does
not compile until it gives its check value.

## Behaviour worth knowing

"CRC-16 CCITT" alone means at least four different functions. Take the name and
the numbers from the catalogue at reveng.sourceforge.io.

## Tests

`crc_test_crc`, labelled `crc unit`.
