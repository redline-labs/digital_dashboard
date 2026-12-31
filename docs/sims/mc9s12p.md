---
title: mc9s12p
parent: Simulators
nav_order: 7
---

# mc9s12p

## Overview

The on-chip modules of the Freescale MC9S12P32 around an [hcs12](hcs12.html)
core: the memory map control with the flash page window, the clock and power
unit, the ports, the timer, the ADC, the flash controller and the CAN controller,
composed as `Mc9s12p`. A board model connects its pins to the world;
[racegrade_tc8_sim](racegrade_tc8.html) is the one in the tree.

Where firmware touches something the model does not implement, the module logs a
`model gap:` warning once rather than failing.

## Public headers

| Header | |
| --- | --- |
| `mc9s12p/soc.h` | `Mc9s12p`: the core and every module, wired. |
| `mc9s12p/map.h` | The memory map, the modules' addresses and the interrupt wiring, checked at compile time. |
| `mc9s12p/mscan.h` | `Mscan`: the CAN controller as a node on a [common](common.html) bus. |
| `mc9s12p/flash.h` | The flash commands with their checks and times, and the arrays. |
| `mc9s12p/cpmu.h`, `mc9s12p/mmc.h`, `mc9s12p/ports.h`, `mc9s12p/tim.h`, `mc9s12p/atd.h` | One per module. |
| `mc9s12p/stub.h` | Modules whose registers are storage: SCI, SPI, PWM, debug. |

## Behaviour worth knowing

An access where the part has nothing resets it, as on the part.

The bus clock follows the PLL: a change of the multiplier takes the lock time, and
the watchdog, the timer and the bit rate go by the clock there is.

A flash command takes its time, and the array changes when it ends. On the part
the P-Flash cannot be read meanwhile, so a driver has to run from RAM; here one
that does not goes on.

Not modelled: a crystal, the low-voltage and temperature monitors, the ADC's
external trigger, the timer's outputs and pulse accumulator, CAN bus errors and
time stamps, and flash security.

## Tests

| Target | Proves |
| --- | --- |
| `mc9s12p_test_modules` | The modules register by register: clocks, watchdog and reset flags, conversions and their times, the timer, flash commands and what they refuse, the page window, and CAN timing, priority, filters, the five-deep receiver and sleep. |
