---
title: mscan
parent: Simulators
nav_order: 19
---

# mscan

## Overview

What every Freescale MSCAN has in common: the layout of its message buffer, its
acceptance filters, its bit timing, and which transmit buffer goes next. It is
header-only and `constexpr`, in `sims/peripherals/mscan`.

It is not a CAN controller. The MSCAN08 of the [gz60](gz60.html) and the S12MSCAN
of the [mc9s12p](mc9s12p.html) differ in their registers, their receiver's depth
and their interrupts, so each SoC has its own device and uses these rules.

## Public headers

| Header | |
| --- | --- |
| `mscan/buffer.h` | Identifiers and frames to and from a buffer's bytes, filters, the bit rate, a frame's length on the wire, transmit order. |

## Using it

Link the CMake target `sim_mscan`.

## Tests

| Target | Proves |
| --- | --- |
| `mscan_test_buffer` | Identifiers and frames there and back, filters in each mode, bit timing, and which buffer is sent first. |
