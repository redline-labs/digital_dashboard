---
title: atmega32c1
parent: Simulators
nav_order: 7
---

# atmega32c1

## Overview

The Microchip ATmega32C1 around an [avr](avr.html) core, from the public data
sheet: the ports, timers 0 and 1, the CAN controller, the EEPROM, the watchdog,
the reset causes and the place of the interrupt vectors, composed as
`Atmega32c1`. A board wires its pins and its CAN bus to the world;
[grayhill3k_sim](grayhill3k.html) is the one in the tree.

The remaining modules (ADC, PSC, SPI, LIN/UART, DAC, comparators, external and
pin-change interrupts, the clock prescaler, self-programming) are storage. The
first use of one of their registers is logged as a `model gap:` warning.

## Public headers

| Header | |
| --- | --- |
| `atmega32c1/soc.h` | `Atmega32c1`: the core and every module, wired; `Config` with the fuses and the clock. |
| `atmega32c1/ports.h` | Pins: what the board drives, what the CPU drives, and `listen()` for the edges a board cares about. |
| `atmega32c1/can.h` | The CAN controller as a node on a [common](common.html) bus. |
| `atmega32c1/timer.h`, `atmega32c1/eeprom.h`, `atmega32c1/system.h` | One per module. |
| `atmega32c1/registers.h` | The register addresses. |
| `atmega32c1/map.h` | Which peripheral has which registers and vectors, checked at compile time. |

## Behaviour worth knowing

A CAN frame takes the time its bits take at the programmed rate, without stuff
bits, and arbitrates against the frames waiting outside. Every frame is
acknowledged: there are no error frames and the error counters stay at 0.

A compare output is reported as a duty cycle, not as edges. The port register
of such a pin still reads as the port's.

`Ports::on_output` reports every change of a pin until `listen()` narrows it. A
board that names the edges it needs saves the simulator most of the work of
firmware that shifts data out by hand.

An EEPROM write takes its 3.4 ms or so and needs the enable sequence, as on the
part. The CPU is not halted for the few cycles an access costs there.

## Tests

| Target | Proves |
| --- | --- |
| `atmega32c1_test_modules` | The modules register by register: port levels and edges on every engine, timer flags and duty, the EEPROM's sequence and time, the watchdog, vectors in the boot section; CAN bit rate, frame times, arbitration, filters and page registers. |
