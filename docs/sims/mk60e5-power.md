---
title: mk60e5 supply, monitor and EEPROM
parent: Simulators
nav_order: 5.92
---

# mk60e5 supply, monitor and EEPROM

Three parts of the MK60E5 brake control unit: what makes the microcontroller's
supply of the battery and the ignition, the watchdog chip that enables the valves,
and the serial EEPROM. This page has what they do and what the models in
`sims/boards/mk60e5/board` make of them.

| Part | Where | Model |
| --- | --- | --- |
| Regulator, ignition input, self-hold | in the valve ASIC | `Regulator`, `board/regulator.h` |
| Safety monitor | queued SPI, select 1 | `SafetyMonitor`, `board/safety_monitor.h` |
| EEPROM, ST M95160-W | queued SPI, select 2 | `Eeprom`, `board/eeprom.h` |

There is a data sheet for the EEPROM only. What is called measured was measured on a
unit in November and December 2026, at room temperature. Its supply was set at the
connector, and most readings were taken every millisecond.

KL30 is the battery, KL15 the ignition. The ASIC's registers that matter here are named
by their address; a write goes to the address with bit 2 set, so 0x260 is written as
0x264. The [ASIC's page](mk60e5-asic.html) has the whole register map, and the relay,
the test supply and the drivers that the monitor enables are on the
[valves' page](mk60e5-valves.html).

Whether the board decodes the SPI select as a number or uses each bit as a line is not
known. As lines, the ASIC's select 5 would assert the monitor's too. A scope on the
chips' select pins would tell.

## Supply

### The regulator

| | Measured | Model |
| --- | --- | --- |
| Starts at | 5.85 V, both times | 5.85 V |
| Drops out at | 5.50 V, once 5.45 V | below 5.5 V |
| Hysteresis | 0.35 to 0.4 V | 0.35 V |

These were found in steps of 50 mV, at one temperature. They decide whether the
microcontroller lives through a crank.

The unit draws about constant power: 0.207 A at 13.5 V and 0.286 A at 6.5 V. After the
drop-out 0.03 A was left, which was the test equipment's K-line adapter. The model has no
supply current.

An undervoltage does not reset the microcontroller as such. Held for 10 s each at 5.90,
5.70 and 5.55 V, it ran on with its reset status unchanged. After a drop-out at 5.50 V,
and after a dip to 4.7 V, it came back with power-on, 0x08, as the only
[reset cause](sc560002-system.html#resets). What a dip does that is too short for the
regulator and long enough for the core is not known: the supply at hand could not make
one.

### The ignition and the self-hold

The regulator runs while KL15 is high or the self-hold is set. Bit 5 of the ASIC's
register 0x260 releases the hold.

| | |
| --- | --- |
| Measured | With KL15 high, 0x20 and 0x30 written to 0x260 release nothing: the unit stayed up at 0.25 A. 0x08 and 0x10, tried for comparison, did nothing either. |
| Measured | A program that never touched the hold lost its supply at once with KL15. Another, which writes 0x20 when it has finished, was off within 0.25 s of KL15. |
| Inferred | That with KL15 low bit 5 is what releases it, and no other write of that program. |
| Not known | The delay from the write to the loss of the supply, and what the other bits of 0x260 do with KL15 low. |

In the model the hold is set at every power-up. A release is ignored while KL15 is
high, and takes the supply at once when it is low.

{: .warning }
The first of the two measured programs does not fit that: it never released the hold,
and in the model the unit would have stayed on. Perhaps the hold is not set at power-up
but by a write that is not known. Do not rely on the unit staying up without one.

0x260 does not read back what was written. From power-on it reads 0x088, and after a
write by this rule, which fits all 640 readings of a run over its data bits:

| Read bit | |
| --- | --- |
| 2:0 | Data bits 2:0. |
| 3 | A flag: data bit 0 sets it, data bit 1 clears it. |
| 6:4 | Data bits 5:3. |
| 7 | A flag: data bit 3 sets it, data bit 4 clears it. |

The clearing bit wins, and a write with neither keeps the flag. Data bits 9:6 change
nothing. So from 0x088 the writes 0x10, 0x08, 0x20 and 0x30, each followed by one of 0,
read 0x028, 0x098, 0x0C8 and 0x068. With KL15 high no data bit changes any other
register, a pin or the supply current. What the bits stand for is not known. This
reading is the ASIC model's; the regulator takes only bit 5.

Register 0x238 has no known meaning and the model ignores it.

KL15 is seen in three places: bit 8 of the ASIC's register 0x2D0, which is 1 while KL15
is low, and bit 4 of the microcontroller's ports A and C, which follow the level. The
port bits were seen to change in the same sample of 10 ms as KL15 itself. A program that
reads 0x2D0 in turn with other registers saw its bit 20 to 31 ms after the edge; the same
program sees it after 3 ms in the model. Where the difference comes from is not known.

### Power-up and loss

A power-up, the first included, is a power-on reset with a new pseudo-random pattern in
the RAM. At a loss the microcontroller stops and time runs on. What the chips around it
lose:

| Chip | |
| --- | --- |
| EEPROM | The write cycle in progress, see [below](#power-lost-in-a-write-cycle), and the write enable latch. |
| ASIC | Its registers. Its timed sequences start again at the power-on. |
| Safety monitor | Everything. It starts in its error state. |
| Valve latch | Its bits. |
| Relay driver | The command it is being sent. This one is assumed. |

Any other reset leaves these chips supplied. The EEPROM, the ASIC and the latch do not
notice it; the monitor goes to its [error state](#error).

### Wiring the model

`Regulator` has three nets: `power_good()`, `ignition()` and `rail()`, the volts of KL30.
It needs a clock (`connect_clock`), the ASIC's writes (`asic_write`), and `init()` once
all is connected, which tells the listeners of the last two the first levels.

The listeners of `power_good()` are called in the order they were added. The
microcontroller's reset block has to be the last one, so that its power-on finds the
other chips supplied. Add the regulator to the machine before the reset block too.

`set_inputs` takes the time of the change. The nets, the EEPROM's broken write and the
event log have that time, which may be a little before the instruction that has just
ended: the microcontroller stops or starts at an instruction's end, so the one that runs
across the change completes.

`cut_on_write` arms a cut of the supply inside an EEPROM write cycle: the first that
starts after a given time, or the first that writes into a given range. It takes the
fraction of the cycle and the time the supply stays away.

`log()` keeps the first 1,000 events: power on and off, resets with their cause, the
hold's release, the first release refused, and the entry into a boot loader.
`event_count()` counts them all, and seeds the RAM's pattern at a power-up.

## Safety monitor

A watchdog with challenge and response. The microcontroller sends it a byte about every
10 ms. As long as the bytes are right, come in time and its error path works, the monitor
enables the valve supply's relay, the valve drivers and the pump's driver. There is no
documentation of the chip: this comes from what software has to send it and from
measurements.

It has no influence on the microcontroller itself. After 1 s of good challenges it was
left without any, or given a wrong byte: it went to its reset state and the
microcontroller ran on. Its program had 2 s left and finished, and 15 s and 8 s later it
still answered with its reset status unchanged.

### A challenge

One select of two frames of 8 bits: 0x00 and the challenge byte. During the select, the
microcontroller's error output has to rise once. Software provokes an error between the
two frames to do it. The queued SPI must hold the select until then; attach the model
with `SelectRelease::WhenDoneIsRead`, so that the select stays asserted until software
has seen the queue done.

The bytes are the steps of a shift register of 9 bits, a byte b and a bit x:

```
b' = (b & 0x77) * 2 + ((b >> 3 ^ b >> 2) & 0x10) + ((x ^ b >> 1 ^ b) & 1)
x' = bit 3 of b
```

The chip runs the same register and compares. The bytes 0x05 and 0x81 are the seed: the
second loads the register with b = 0x81 and x = 0, and the sequence goes on with 0x13,
0x26, 0x4D, 0x9B, 0x37. Its period is 210, and it contains neither 0x05 nor 0x00. So 0x05
always starts a new seed and 0x00 is always wrong.

### States

| State | Outputs | Status word | Reply |
| --- | --- | --- | --- |
| Error | off | 0x3E0 | C0 10 |
| Reset, and while it is seeded | off | 0x360 | C0 00 |
| Running, drivers held | on | 0x124 | 40 80 |
| Running, drivers released | on | 0x024 | 00 80 |

The status word is the first reply of every transaction with the ASIC:

| Bit | |
| --- | --- |
| 9 | The monitor's outputs are off: reset or error. |
| 8 | The drivers are held, see [below](#the-drivers-release). |
| 7 | The monitor is in error. |
| 6 | The monitor is not running. |
| 5 | Always set. |
| 4 | Set from the second write of 0x2F4 after a power-on in some runs. What it means is not known, and the model never sets it. |
| 2 | The monitor is running. |

Bits 9, 7 and 2 are the monitor's in the model, and the others the ASIC's.

The reply is the two bytes of the challenge's own select. It tells the state that the
challenge found, before its byte counts: a byte 3 ms early still got 40 80. Three bits of
the first byte have other meanings:

| Bits | |
| --- | --- |
| 0x14 | Set from power-on until 0x001 is written to the ASIC's register 0x2D0: 54 80, D4 00, D4 10. What they stand for is not known. |
| 0x40 | While running: the drivers are held. |
| 0x08 | The ASIC has seen an over-voltage. |

### Seeding

0x05 takes the chip out of error or reset, 0x81 loads the register, and the right first
step, 0x13, starts it: the status word is 0x124 in the same millisecond. A second 0x05
does no harm. Bytes of the sequence are refused until there was a 0x05. In the model any
other byte during the seed leads back to reset.

0x05 while running, in time or 3 ms early, resets the chip and counts as the seed's
first byte: 0x81 and 0x13 may follow.

The seed works with 10 ms between its bytes and not with 30 ms. The model gives them the
same time as a challenge.

On the unit one seed in five from the error state failed: 0x05 gave reset and 0x81, 10 ms
later, error. The next try worked. The model always takes it.

### The window

| Time since the last challenge | Measured | Model |
| --- | --- | --- |
| 4 ms | reset | too early below 4.5 ms |
| 5 to 10 ms | taken | taken |
| 10 ms, nothing sent | running | running |
| 11 ms, nothing sent | reset | a timeout after 10.5 ms |

The model's bounds are the midpoints, in time of the chip's own clock. What they are at
other temperatures is not known.

A microcontroller that slows down fails the window too. When the
[reference of the clock synthesizer was lost](sc560002-system.html#losing-the-reference)
and the core ran on at a quarter of its speed, the monitor was in reset 70 to 80 ms
later and the relay opened about 4 ms after that. The CAN transceivers stayed on.

### Reset

A wrong byte, an early one and a timeout lead to reset. From power-on each acts within
1 ms.

After 0x010 was written to the ASIC's register 0x2C8 a wrong byte and a timeout act
later: the chip was still running 5 ms after a wrong byte and in reset after 6 ms, and a
stopped sequence ended 16 ms after its last challenge instead of 11. 5 to 5.5 ms fits
both, and the model takes 5.25 ms. Until then the outputs stay on. The ASIC keeps the
write through a software reset and loses it with its supply, like that of 0x2D0.

Once the reset is decided nothing prevents it. Any challenge before it is due brings it
at once (measured with a byte 2 ms after a wrong one: reset within 1 ms). Whether an
early byte's reset is delayed as well was not measured; in the model it is not.

The first violation decides. 1 to 8 good challenges after a seed and then a wrong byte
always gave the same reset 6 ms later, so there is no count of errors.

### Error

Two things lead to error, each within 1 ms:

- a challenge while running in which the error output did not rise;
- a rise of the error output outside a select, while running or in reset. During the
  seed it was not tried, and the model takes it as in reset.

Only 0x05 leads out. Bytes of the sequence, 0x00 and 80 ms of waiting did not, and
another error changes nothing.

Entering the error state switches both CAN transceivers off, from running and from
reset alike. They are switched by the ASIC's register 0x248, whose bit 7 reads the
monitor's error and bit 6 the transceivers on. A seed clears bit 7 and leaves them off;
only a new write of 0x090 turns them on. A reset of the monitor does not touch them.

{: .warning }
A program that lets the running monitor go to error is off the bus until it writes 0x248
again or the unit loses its supply. End a test of the monitor with that write.

The error output is that of the [D5 error module](sc560002-system.html#error-modules).
An injected error that sets flags in both modules counts. An uncached read of a flash
word with an uncorrectable error, which set a flag in F5 only, did not, and the chip went
to error. Cached, the
same read sets one in D5 in the model and counts. That a unit does this was not shown
directly.

A reset of the microcontroller leads to error as well, from running and from reset. This
was seen after a software reset in every one of 8 runs, with a valve driven. Its current
ended within 67 ms, which is as close as it could be timed, and is no more than a timeout
would have taken. What of the reset causes it, the error output or the start after it, is
not known. In the model every kind of reset does it, at once.

A soft reset of the ASIC, bit 0 written to its register 0x008, takes the monitor to
reset.

### Selects of another length

| Frames, while running | Measured |
| --- | --- |
| One | Error, with an error edge after it or without. |
| Three: 0x00, the byte, 0x00 | The challenge of the first two. Without the error edge inside, error. |

In one run the same byte was sent again 5 ms after a challenge of three frames, and the
chip was in reset only 15 ms after that challenge. The model takes the repeat as a wrong
byte and resets 6 ms after it. This is not explained.

Other lengths, another first byte, and any odd select in reset or error were not tried.
The model logs a warning once. While running it takes them as a wrong sequence, which
leads to reset.

### The drivers' release

Bit 8 of the status word is set from power-on. It clears 1 ms after one of the two ways
to supply the valves is first switched on while the monitor runs: the relay, or the
ASIC's test supply. The pump's drive alone does not clear it. Then it stays clear for the
rest of the power cycle, through the end of the request, a reset of the monitor and a
dip to 8 V. While the monitor does not run the bit reads 1 all the same.

An over-voltage sets it for the rest of the power cycle, and no request clears it again.
The relay closes and the valves work in either case. Nothing else was found to differ,
and the model makes nothing depend on it.

The board calls `release_drivers` when the relay's contact closes, or 0.5 ms after the
test supply was requested. Less than a millisecond lies between the relay's request and
its contact, so which of the two counts on a unit is not known.

### Over-voltage

The ASIC's threshold is between 17.51 and 17.76 V; its model takes 17.635 V. In the
millisecond it is crossed

- the monitor goes to reset, or stays in error if it was there;
- the ASIC clears its output requests and the relay opens;
- bit 7 of the ASIC's register 0x2D0 sets.

While it lasts every challenge, the seed's too, is answered C8 00, or C8 10 in error, and
has no effect. When the supply is back, the first challenge still gets C8 and counts as
usual, and it clears 0x2D0 bit 7 from the next millisecond on. Without a challenge the
bit stays set until the supply is lost: reading it does not clear it. Challenges answered
while the supply is too high do not clear it either.

What an error edge does meanwhile, and whether the ASIC's soft reset clears the bit, was
not measured. The model takes the edge as in reset and keeps the bit.

### What is not known

- Some early runs had replies without the bits 0x14 and yet a reset within 1 ms of a
  wrong byte, as if 0x2D0 had been written and 0x2C8 not. No sequence of writes, resets
  and programs brought that back.
- In some runs without the write of 0x2C8 the reset came 16 ms after the last challenge.
- Other values for 0x2D0 and 0x2C8 than those above were not tried. The model takes
  them as the write's absence.
- The unit shows what a byte causes in the next sample, 1 ms later, and what an error
  edge causes in the same one. The model does both at once.

### Using the model

It is a `sc560002::SpiSlave`. Besides the select it takes a clock (`connect_clock`), the
error output (`err_line`), the two configuring writes and the over-voltage as questions
it asks the ASIC (`replies_configured`, `reset_delayed`, `report_over_voltage`), and
`on_mcu_reset`, `power_reset`, `asic_reset`, `hold_in_reset` and `release_drivers` when
those things happen. It calls `before_change` before its outputs change, so that the
valves' currents are integrated up to then, and `on_error_entered` for the transceivers.
`enable_ends` is the time at which the outputs will drop if nothing more comes.

`set_reset_after` adds a reset output that the unit does not have: after the chip has run
once, that long without a good challenge pulses the microcontroller's reset. It is off
unless set.

## EEPROM

An ST M95160-W: 2 KiB, pages of 32 bytes, frames of 8 bits. The package of one unit is
marked `95160WQ` and `ST K011S`. The marking was not decoded. The part is taken to be the
generation of 2005 in its automotive grade 3, −40 to 125 °C, on the newer process /W:
up to 5 MHz and at most 5 ms for a write. The older process allows that grade only 2 MHz
and 10 ms. The data sheets are ST's M95160/M95080 of 2005, and DocID022580 revision 8 of
2015 for what the older one leaves out.

### Instructions

| Byte | | |
| --- | --- | --- |
| 0x06 | WREN | Sets the write enable latch, WEL. |
| 0x04 | WRDI | Clears it. |
| 0x05 | RDSR | Reads the status register, as often as it is clocked. |
| 0x01 | WRSR | Writes its non-volatile bits. |
| 0x03 | READ | Two address bytes, then data to the end of the select. |
| 0x02 | WRITE | Two address bytes, then the data. |

After any other byte the chip waits for the select to rise. 0x82 and 0x83, the
identification page of the M95160-D, are not on this part.

What changes something is executed when the select rises, and only if it rises right at
the instruction's end: WREN and WRDI after their 8 bits, WRSR after one data byte, WRITE
at a byte boundary after at least one. WRITE and WRSR need WEL. WEL is cleared at the end
of their cycle, and at power-up.

Address bits 15:11 mean nothing, so the array repeats every 0x800. Measured: reads at
0x800, 0x1000, 0x1800, 0x2000, 0x4000 and 0x8000 equal those at 0, and a READ past 0x7FF
goes on at 0. A WRITE rolls over inside its page of 32 bytes (measured); of more than 32
bytes the last ones count.

### Status register

| Bit | | |
| --- | --- | --- |
| 7 | SRWD | With the /W pin low the register cannot be written. Non-volatile. |
| 6:4 | | Read 0. |
| 3:2 | BP1:BP0 | Protected: 0 nothing, 1 from 0x600, 2 from 0x400, 3 all. Non-volatile. |
| 1 | WEL | The write enable latch. |
| 0 | WIP | A write cycle is in progress. |

Measured: 0x00 at rest and 0x03 in a cycle. A WRITE without WEL changes nothing, and one
that the block protection refuses leaves WEL set. A WRSR that SRWD and /W refuse is taken
to do the same. Nothing in the status tells that a write was refused. The model has /W
high unless `set_wp_pin` says otherwise; what the board does with the pin is not known.

### The write cycle

It starts when the select rises. During it only RDSR is answered; anything else is
ignored. The cells show the new values at its end. In the model the select rises at the
end of the queue's frames, not when software sees them done.

| | |
| --- | --- |
| Measured | 2.55 ms (2.543 to 2.579 over 384 cycles), the same for 1, 4, 16 and 29 bytes and for every pattern, all 0xFF included. |
| Data sheet | 5 ms at most. |
| Model | 5 ms, the slowest part that software must live with. `set_write_cycle_s` sets another. |

### The clock

The part takes the SPI modes 0 and 3. The whole array read without an error at 0.5, 1,
1.43, 2, 2.5, 3.33 and 5 MHz, twice each. A READ of 28 bytes took 528.8 µs at 0.5 MHz and
54.5 µs at 5 MHz, which is 31 frames of 8.5 bit times to within 1.9 µs. The command's
prescaler 2 with a divisor of 5 gives 2 MHz at 80 MHz; see
[how long a queue takes](sc560002-serial.html#how-long-a-queue-takes).

### Power lost in a write cycle

The data sheets ask for the supply to stay up to the end of the cycle and do not say what
is left otherwise, and it was not measured. The model assumes that the first half of the
cycle erases the addressed bytes and the second programs them, one after the other in
each. Bytes that the cut did not reach keep the old value in the first half, and stay
erased in the second. An erased cell is 0x00. A WRSR that is cut keeps the old status.

### Limits of the model

Not modelled are /HOLD, the SPI mode, the limit of the clock, and the rule that the
select has to fall once after a power-up before the first instruction counts.

`set_stuck_from` keeps a cycle from ending, so WIP stays set. If the supply is lost then,
the cycle counts as three quarters done. A snapshot falls between selects and has no
instruction in progress. It leaves out the write time and the fault, which are settings.

`sims/devices/spi_eeprom` is not used here. It is a part of one address byte whose writes
take no time, and it clears WEL on a refused write.

## Faults

Under the prefix that each part is given:

| Point | Effect | |
| --- | --- | --- |
| Regulator, `.hold` | `stuck` | The self-hold ignores its release. |
| Monitor, `.challenge` | `flip` | The bits set in `bits` of the challenge byte arrive inverted. |
| Monitor, `.select` | `open` | The select line is cut. Software's provoked errors then fall outside a challenge, so the monitor goes to error and the CAN transceivers off. |
| Monitor, `.clock` | `stuck` | The monitor's oscillator runs at `level` times its speed. |

## Tests

`ctest -L mk60e5`:

| Test | |
| --- | --- |
| `mk60e5_test_regulator` | Thresholds, hold, order and time of the nets, cuts in a write cycle, log, snapshot. |
| `mk60e5_test_safety_monitor` | Register, seed, window, delayed reset, errors, odd selects, release, over-voltage, faults, snapshot. |
| `mk60e5_test_eeprom` | Instructions and where the select rises, addresses, protection, the cycle, power loss, a stuck cycle, snapshot. |
