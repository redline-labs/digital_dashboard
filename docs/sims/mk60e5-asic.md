---
title: mk60e5 ASIC
parent: Simulators
nav_order: 5.93
---

# mk60e5 ASIC

One custom chip of the MK60E5 brake control unit drives the valves, the pump and the
fail-safe relay, reads the pressure and wheel speed sensors, switches the CAN
transceivers and makes the microcontroller's supply. This page has its protocol, its
registers and its converters. What hangs on its drivers is on the
[valves' page](mk60e5-valves.html); the regulator and the safety monitor are on the
[supply's page](mk60e5-power.html).

The chip is marked `TI 5895-5120.1E`. It is made by Texas Instruments for this unit and
there is no data sheet. It is related to the TPIC7218 but is not one, and the register
map of that part does not apply.

Everything called measured was measured on a unit at room temperature in November and
December 2026, over the unit's own SPI. The rest is an assumption and says so.

| Model | In `sims/boards/mk60e5/board` |
| --- | --- |
| `Asic` | The frames, the registers, the sensors' channels, the soft reset. |
| `asic_registers.h` | Every register's address, power-up value and write mask, the bits that are understood. |
| `DriverSense` | The mux and the converter that look at a driver's output. |
| `PressureTest` | The test sequence of the pressure sensors. |
| `set_asic_power_up_registers` | What the channels read on a healthy board at rest. |

## Frames

The chip is on select 5 of the [queued SPI](sc560002-serial.html) with frames of 10
bits, at 8 MHz.

A frame is an address word or a data word. The address word is the register's address, a
multiple of 8 up to 0x3F8; its bits 9:3 are the register's index. Bit 2 set makes it a
write, and the frame after it is the data. So 0x128 is read with the word 0x128 and
written with 0x12C. This page names a register by its address without bit 2.

A reply belongs to the frame before it:

| The frame before | Reply |
| --- | --- |
| none, the first of a select | The status word. |
| a read's address | The register. |
| a write's address | The register before the write takes effect. |
| data | 0 |

Register 0 reads 0 inside a select, so a word of 0 at the end fetches the last reply.
The bits of the status word are in the
[monitor's section](mk60e5-power.html#the-drivers-release). A frame always moves ten
bits; the model ignores any others.

{: .warning }
Whether the board decodes the select as a number or uses each bit as a line is not
known. As lines, select 5 asserts selects 1 and 4 too: the safety monitor and the valve
latch. Until a scope has been on the chips' select pins, software that experiments with
selects of other chips should expect the latch to take a pattern.

## Register file

There are 128 registers. Those that are not listed read 0 at power-up. Everything that
stores takes all ten bits unless the table says otherwise; the mask was measured for the
registers with one in the table and for 0x170, 0x178, 0x268, 0x280, 0x288, 0x2E0, the
regulator words and the storage cells, and is assumed for the others.

| Register | Power-up | |
| --- | --- | --- |
| 0x008 | 0x0AE | Identification. A write is the [soft reset](#soft-reset). |
| 0x030, 0x038 | | [Driver sense](#driver-sense): the reference, the mux and its node. |
| 0x048 | 0x3FF | Not known. |
| 0x050 to 0x0F0 | | [Converter channels](#converter-channels). |
| 0x100 | 0x008 | [Period of the rail's converter](#words-that-are-understood). |
| 0x108 | 0x0FF | Eight bits. Not known. |
| 0x110, 0x138 | reads 10 | Written: the current level of the front and the rear HSV. Reads 10 whatever was written. |
| 0x118, 0x130 | reads 10 | Setpoint and read-back of the front and the rear USV. |
| 0x120, 0x128, 0x140, 0x148 | reads 10 | The same of the inlets FR, FL, RL, RR. |
| 0x150, 0x160, 0x168 | 0x01B | Six bits. Not known. |
| 0x158 | 0x01B | Eight bits. Not known. |
| 0x170 | 0x200 | Not known. |
| 0x178 | 0 | Not known. |
| 0x180, 0x188, 0x190 | 0x180, 0x280, 0 | [Regulator words](#regulator-words). |
| 0x198, 0x1A0, 0x1A8 | 0x1DC, 0x2B0, 0x00F | Regulator words. |
| 0x1B0, 0x1B8, 0x1C0 | 0x180, 0x280, 0 | Regulator words. |
| 0x1C8, 0x1D0, 0x1D8 | 0x180, 0x280, 0 | Regulator words. |
| 0x1E0, 0x1E8, 0x1F0, 0x1F8 | 0x3D4, 0x01B, 0x180, 0x280 | Looks like one more group of the same kind. Not known. |
| 0x218 | 0 | Nine bits. Not known. |
| 0x220 | 0 | Reads 0 whatever was written. Not known. |
| 0x238 | 0x008 | Four bits. Bit 3 also reads set after a write with bits 2:0 at 0: 0x3FF reads 0x00F and 0 reads 0x008. Not known. |
| 0x240, 0x248 | 0 | [CAN transceivers](#can-transceivers). |
| 0x258 | 0x020 | Not known. Another reading, after a different start-up, was 0. |
| 0x260 | 0x088 | [The regulator's self-hold](mk60e5-power.html#the-ignition-and-the-self-hold). |
| 0x268 | 0x0FF | Not known. |
| 0x270 | 0 | Nine bits. Not known. |
| 0x280, 0x288 | 0x3F0, 0x300 | Not known. |
| 0x290, 0x2A0 to 0x2C0 | | [Wheel speed sensors](#wheel-speed-sensors). |
| 0x298 | 0x00F | Not known. |
| 0x2C8 | 0x001 | [Delay of the monitor's reset](mk60e5-power.html#reset). Bit 0 reads set; whether a write can clear it was not measured. |
| 0x2D0 | | Read: the [state of the supplies](#supply-status). Written: the form of the monitor's replies. |
| 0x2E0 | 0x0EF | Bit 3: filter of the [stage's status](#output-control) bit 0. |
| 0x2E8 | 0x007 | Bit 4: filter of its bit 2. |
| 0x2F0 | | [Output control](#output-control) and stage's status. |
| 0x2F8, 0x300, 0x308, 0x310 | 0 | Cells that keep what is written and do nothing known. |

These read 0 in every state of a unit that was looked at: 0x000, 0x010 to 0x028, 0x040,
0x0F8, 0x178, 0x200 to 0x210, 0x220 to 0x230, 0x250, 0x278, 0x2D8 and 0x318 to 0x3F8,
and 0x2A0 to 0x2C0 without a wheel sensor. Of these 0x178 was found to store what is
written to it.

The registers survive a reset of the microcontroller. They are lost with the supply and
in a soft reset.

### Words that are understood

| Word | Effect |
| --- | --- |
| 0x100 := 0x00F | The rail's converter takes 125 µs for a conversion in place of 115.5 µs. |
| 0x110, 0x138 := level | Bits 7:0 are the [current level](mk60e5-valves.html#hsv) of an HSV. |
| 0x188, 0x190, 0x1B0, 0x1C8 | They [configure the current regulators](#regulator-words). |
| 0x2C8 := 0x010 | The monitor's [reset](mk60e5-power.html#reset) after a wrong byte or a timeout comes 5.25 ms later. |
| 0x2D0 := 0x001 | The monitor's replies lose the bits 0x14 of their first byte. Bit 0 reads back, and the threshold of the supply status' bit 5 moves. |
| 0x2E0 bit 3, 0x2E8 bit 4 | Slow filters. |

Other values of 0x100, 0x2C8 and 0x2D0 were not tried. The model takes them as the
word's absence.

### Words without a known effect

A start-up sequence that a unit works with also writes the words below. Each was written
alone and left out of the sequence, and nothing that can be read changed. The valves,
the pump, the relay, the converters and the monitor were the same with and without them.

| Register | Value | Register | Value |
| --- | --- | --- | --- |
| 0x170 | 0x200 | 0x238 | 0x006 |
| 0x180 | 0x137 | 0x268 | 0x1AA |
| 0x198 | 0x126 | 0x270 | 0x0C0 |
| 0x1A0 | 0x2CD | 0x280 | 0x0FF |
| 0x1A8 | 0x015 | 0x288 | 0x00F |
| 0x1B8, 0x1D0 | 0x22F | 0x2E0 | 0x0E2 |
| 0x1C0, 0x1D8 | 0x01A | 0x2F8, 0x300 | 0x0E5 |
| 0x218 | 0x1FF | 0x308, 0x310 | 0x1FB |

0x2E0 is no current limit of the pump: its other bits changed nothing of a start.
Writing 0x2D8 := 0 and 0x238 := 4 every 10 ms for 55 s changed nothing either, so they
are no keep-alive. The functions of 0x108, 0x178, 0x220 and the flags 0x150 to 0x168 are
not known. The model stores all of these and logs the first write of each, and the first
read of a register that it has no model for.

### Regulator words

Three words for each of four channels start at 0x180, 0x198, 0x1B0 and 0x1C8. Without
four of them the current regulators do not hold their setpoint. What they do then is on
the [valves' page](mk60e5-valves.html#without-the-regulator-words).

| Word | Needed by | Another value written over it |
| --- | --- | --- |
| 0x190 := 0x015 | both USVs | Nothing: the word is an enable. |
| 0x188 := 0x2C5 | both USVs | Detunes them. At 1000 mA the read-back swings between 472 and 544 counts with a period of 10.3 ms, where a tuned one holds within 4. |
| 0x1B0 := 0x1E5 | front inlets | The same as never written. |
| 0x1C8 := 0x1E5 | rear inlets | The same as never written. |

These four are enough at 400, 1000 and 1600 mA. A word counts once it was written with
this value, until the supply is lost or the chip is reset. Which values between work was
not measured; the model takes this one only.

## Soft reset

A write of 0x008 with bit 0 set resets the chip. The other bits change nothing seen.
Measured:

- Every further reply of the same select is 0.
- The registers go back to their power-up values, but 0x240 and 0x238 read 0.
- The configuration, the outputs and the enable of the CAN transceivers are lost.
- 0x2D0 shows no latched bit.
- The safety monitor goes through its reset.
- The microcontroller is not reset.
- The unit's supply current goes from 0.25 A to 0.22 A.

Whether the latch of the over-voltage survives was not measured. The model keeps it.

## Supply status

Register 0x2D0 read. The chip compares the battery at its own pin.

| Bit | Set | Measured |
| --- | --- | --- |
| 0 | After 0x001 was written. | |
| 3, 4 | Below 9.9 V. | 9.8 to 10.0 V |
| 5 | Below 7.4 V, and below 8.25 V once 0x001 was written. | 7.3 to 7.5 V. At 8.25 V set in 691 of 1070 ms, at 8.5 V never. |
| 6 | Below 6.6 V. | 6.5 to 6.7 V |
| 7 | [Over-voltage](mk60e5-power.html#over-voltage), above 17.635 V. | 17.51 to 17.76 V |
| 8 | [KL15 is low](mk60e5-power.html#the-ignition-and-the-self-hold). A level, not a latch. | |
| 9 | Below 7.9 V. | 7.8 to 8.0 V |

Bits 9 and 6:3 latch, and are set after a power-on, so the first read gives 0x278. Every
transfer of the register takes them, the reply to a write's data as well, and leaves
those set whose condition still holds. Other registers do not clear them. No hysteresis
was measured; at 8.0 V bit 9 flickers for 1 to 5 ms when the relay switches.

## CAN transceivers

Register 0x248 switches both transceivers together. They are on after a write with bits
7 and 4 set and off after any other: 0x090 and 0x190 switch on; 0x000, 0x010, 0x080,
0x100, 0x110 and 0x180 switch off. Bit 8 and bit 1 of the address word do nothing seen.
They are off at power-up, after a soft reset, and from when the safety monitor enters
its error; then they stay off until the next write.

| Read | |
| --- | --- |
| Bit 7 | The safety monitor is in its error, which it is from power-on until it was seeded. |
| Bit 6 | The transceivers are on. |
| Bits 5:4 | Taken for a transceiver's fault. Never seen set; the model keeps them at 0. |

Off is a standby. The receivers still pass a signal, a degraded one. The model carries
the state on the net `can_transceivers()`, which the board gives to both controllers,
and there off is off.

Register 0x240 is their mode. It stores every bit but 0 and 5: 0x3FF reads 0x3DE. So
those two are commands, most likely to clear a fault or to start the transceivers again.
The values 0, 0x14A, 0x14A with each of its bits cleared, 0x14B, 0x14E, 0x15A, 0x16A,
0x16B, 0x1CA, 0x24A and 0x3FF changed nothing on either bus. The model stores the
register and does nothing with it.

## Converter channels

All are 10 bits wide.

| Register | Channel | Counts |
| --- | --- | --- |
| 0x078 | Master cylinder's pressure, first output | 0 bar is 0x066 (102) |
| 0x088, 0x0C0, 0x058, 0x068 | The wheels' pressure, first output | the same |
| 0x0E0 | Master cylinder's pressure, second output | 0 bar is 0x398 (920) |
| 0x080, 0x070, 0x0D0, 0x0B8 | The wheels' pressure, second output | the same |
| 0x0F0 | The converter's reference | 512 (511 to 513) from 9 to 16 V |
| 0x090 | The battery | 55.9 per volt, no offset: 755 at 13.5 V |
| 0x050 | The [valve rail](mk60e5-valves.html#the-rails-converter) | |
| 0x098 | The [pump motor's terminal](mk60e5-valves.html#pump-motor) | 66.5 per volt |
| 0x0B0 | An internal supply | 877 to 878 from 9 to 16 V |
| 0x0C8 | Not known | see below |
| 0x060, 0x0D8 | Brake pad wear sensors | 0 in the model: connected and not worn. 1023 when open. |
| 0x0A0, 0x0A8, 0x0E8 | Not known | 0 in the model |

0x0C8 jumps from sample to sample between about 20, 35, 42, 90, 107, 127, 216 and 790 to
830 counts. The model plays sixteen samples of a unit, 10 ms each. 0x0A0 and 0x0A8 jump
between 0 and 850 and 0x0E8 between 20 and 930 every millisecond, as open inputs would.

A level that the plant gives a channel goes in a straight line from one plant step to
the next, so a read between two steps sees the value of its own time. Noise is not
modelled. On a unit it is one count; the master's first output reads 104 in 0.4 to 5 %
of the samples.

### The pressure sensors

The sensors are ratiometric with two outputs. The first rises from a tenth of the scale
at 0 bar, the second falls from nine tenths. A unit read 103, 103, 104, 106 and 103 on
the first outputs without pressure (master, then the wheels) and 921, 921, 919, 919 and
920 on the second.

The second output also plays a test, over and over from power-on: a high level, a low
one, a reference, then the inverted pressure for the rest of the period. The first
output shows nothing of it.

| | Default | `PressureTest::unit_sensors()` |
| --- | --- | --- |
| Period | 260 ms, all alike | 263.56, 262.03, 264.75, 269.43 and 265.53 ms |
| High, 1006 counts | 40 ms | 37.48, 37.25, 37.67, 38.39, 37.83 ms |
| Low, 21 counts | 30 ms | 37.54, 37.29, 37.67, 38.32, 37.73 ms |
| Reference, 617 counts | 40 ms | 37.75, 37.49, 37.84, 38.54, 38.02 ms |
| First high | at power-on | after 64.8 % of a period, 170.1 to 174.6 ms |
| Edges | steps | exponential, 2.4 ms |

The second column is the unit measured, master first. Each sensor has a clock of its own
and each phase is about 14.2 % of its period, so the sensors start together and drift
apart. The master's moves 1.5 ms per sequence against the front left's. In the first 1.8
s the periods read up to 0.3 ms longer, perhaps from warming up.

The references of that unit were 610, 623, 624, 623 and 623 counts. The level stands for
the sensor's temperature. `ref_alt` gives every second sequence another one.

An edge reached 50 % after 1.4 to 2.0 ms and 90 % after 4.9 to 6.1 ms. One lag fitted to
each channel gives 2.21 to 2.26 ms. It lies before the converter, since 0x0C8 jumps from
one conversion to the next. Whether it is a filter at the input, the sensor's output or
a slow edge of the test itself is not known, so the model puts no lag on the pressure.
The periods of a car's sensors were not measured.

## Wheel speed sensors

The sensors are active ones with a current interface of 7, 14 and 28 mA. Besides the
edges, which go to the microcontroller's timers, they send the direction and the state
of the air gap.

| Register | |
| --- | --- |
| 0x290 | Two fault bits for each sensor: 1:0 front left, 5:4 front right, 7:6 rear left, 3:2 rear right. The pairing is not confirmed on hardware. 0 in the model. |
| 0x2A0, 0x2B0, 0x2B8, 0x2A8 | Status of front left, front right, rear left, rear right. Bit 3: the direction is valid. Bit 4: the direction. |
| 0x2C0 | The sample word, 0x0F8 in the model. Three bits set or more mean that the sensors are connected. |

A unit without sensors reads 0x055 in 0x290 in every state from 10 to 15 V and 0 in the
others. Nothing was measured with sensors connected.

Sensors on the left and on the right are mirror images, so one side reads bit 4 set when
it turns forward. The model takes the right ones; `set_wss_forward_high` changes that.
Below 0.05 km/h a sensor gives no edges and keeps its last direction. The air gap and
the fault bits do not change in the model.

## Output control

Register 0x2F0 switches the outputs and reads what the stage says of them.

| Written | |
| --- | --- |
| Bit 0 | Requests the relay. |
| Bit 2 | Drives the pump motor, with bit 7 only. |
| Bit 3 | Switches the test supply on. |
| Bit 4 | Switches an output that has no load. |
| Bit 5 | Takes back a relay request that went unanswered. |
| Bit 7 | Enables the pump's driver. Bit 2 or bit 7 alone drives nothing. |
| Bits 1, 6 | Nothing seen. |

| Read | Set when | After |
| --- | --- | --- |
| Bit 0 | The relay is requested, its driver is [shut](mk60e5-valves.html#the-relays-driver) and its contact is open. | 19.5 ms with 0x2E0 bit 3 set, else within the next millisecond. |
| Bit 2 | The pump is driven and no current flows. | 19.5 ms with 0x2E8 bit 4 set at the start of the drive, else within 1 ms. Clears within 1 ms. |
| Bit 3 | The test supply is on, the relay open, and a coil loads it. | 20 ms. A load of 10 ms never shows. Held for 2 ms. |
| Bit 4 | Bit 4 was written. | 0.5 ms |
| Bit 6 | No motor current flows. | Clears 94 µs after the write that starts the motor, sets 20 µs after the stop. Measured 79 to 94 and 8 to 16 µs. |
| Bit 7 | It was written. | |

Bit 0 latches and survives the end of the request. It holds the relay open until bit 5
is written, and the first transfer after that still reports it. With the fast filter
only the report is earlier: the latch still takes 19.5 ms, which is assumed. Bit 3 does
not show while bit 0 is set.

Whether bit 6 follows the stage's current or the terminal's voltage is not known. No bit
reports an over-current. Above the over-voltage threshold the register is cleared and
takes no write.

{: .warning }
One contradiction is open. In the reply to a write, the model shows bit 3 without its
filter: a coil loads the test supply now or did in the last 2 ms. Software on a unit
relied on that after loads of 2 ms. Measured directly, the bit was filtered in a write's
reply too.

## Driver sense

A mux selects one driver output, and a converter compares its node with a reference. It
is how the chip looks at the current of a valve that has no setpoint register.

Writing 0x038 selects with bit 3 set the output of latch bit 2:0. The outlets cannot be
selected.

| Mux | Output | Mux | Output |
| --- | --- | --- | --- |
| 8 | HSV front | 12 | USV rear |
| 9 | USV front | 13 | HSV rear |
| 10 | Inlet front right | 14 | Inlet rear left |
| 11 | Inlet front left | 15 | Inlet rear right |

Reading 0x038 gives the node and 0x030 the reference.

### The conversion

The converter runs free with a cycle of 143.82 µs (143.815 to 143.822; no other period
from 110 to 165 µs fits). A conversion begins with a write of the mux or a read of 0x030
and is done when a cycle has ended since, 0 to 144 µs later. Until then 0x030 reads 0.
The node reads 1 if a write began the conversion and 0 if a read of 0x030 did.

A good read of 0x030 hands the node to the next read of the node, once, in the same
select or a later one. That next read is a read of 0x038 or the data frame of a write to
it. Only a read of 0x030 does this, and one that is not ready takes back what an earlier
one handed.

The model starts the cycle at power-on. On a unit its phase was another one after each
power-on. Between 2 and 29 % of a run's readings do not fit one phase, and why is not
known.

### What a node shows

| State | Node | Reference |
| --- | --- | --- |
| Not driven | 8 counts at 10 V, 10 from 13.5 V; 0 while the relay's driver is shut | 1009 (1007 to 1011) |
| Regulated valve | 51 counts per 100 mA | 1029.3 − 0.958 × node |
| HSV rising on the full rail | 440 counts after 2 ms, 680 after 3, 932 after 5.5 at 13.5 V, in proportion to the rail | 1009 less 0.909 (front) or 0.875 (rear) for each count above rest |
| HSV at its level | level × 4 | 1034 (front) or 1047 (rear) − 0.983 × node |

The regulated scale was 510 counts at 1 A from 10 to 16 V, 150 to 162 at 300 mA, 304 to
336 at 600 mA and 764 to 770 at 1500 mA. With the relay open the test supply moves no
node.

When an HSV first reaches its level its node overshoots and settles to level × 4 × (1 +
a e^(−t/τ)). For the level 0x0E9, a is 0.08 and τ 5.8 ms. For 0x035, a is −0.25 and τ
1.2 ms: 168 counts after 1 ms and 212 from 12 ms on. Between these two the model
interpolates. An HSV without a level stays on the rising curve. This is of the node
only; the coil's current does not overshoot in the model.

After the release the node keeps its value for 0.6 ms and is then at rest.

### The gap

On the selection of an HSV that was just latched no cycle ends from 0.2 ms after the
latch until the current reaches the level: 5.5 ms at 0x0E9, less than 1 ms at 0x035. A
read of 0x030 in that time gets no new conversion. One that was done before the gap is
still returned once, and a conversion that a write of the mux began still ends.

With the mux at 0 and the front HSV latched, the node reads 1 and the reference 0 until
the level is reached, and the front HSV's node from then on.

### Rewriting the mux

When the mux is written again and again with the selection that it holds, each within 2
ms of the last, the node in the write's own data frame is too small on a latched HSV. It
is about 0.6 of the node on the full rail, 0.5 as the regulation begins and 0.91 from 12
ms on. A read of 0x038 gets the whole node. The coil's current is not lower, to within 2
%. Why it happens is not known, and it was measured at one level only.

Not modelled: readings within 1 ms of such a rewrite are high, up to 1022, and fall. And
on a unit a conversion was not ready 0.1 ms after a write during the full rail.

## Using the model

```cpp
Asic asic(site);                    // the fault points' place
asic.connect_clock(clock);
asic.connect_monitor(&monitor);
asic.connect_valves(&valves);
set_asic_power_up_registers(asic);  // a healthy board at rest
```

The supply comes in through `on_battery`, `on_ignition`, `power_on` and `power_reset`.
An observer of every write is `on_write`; the regulator listens there for the release of
the self-hold. Without a monitor the status word is `set_status`'s, and without valves
the outputs have no loads.

`set_fixed_register` gives a register a level from outside whatever is written to it,
and `ramp_fixed_register` one that moves between two times. A snapshot has the
registers, the ramps and the held bits of the faults. It leaves out the level sequence,
the settings of the pressure test and the sensors' polarity.

## Faults

Under the chip's prefix:

| Point | Effect | |
| --- | --- | --- |
| `.reg` | `stuck` | Bits of the reply to reads of one register are held. `select` is the address shifted right by 3; with (c + 1) << 8 added the fault holds only while the sense mux selects channel c. `mask` and `bits` are the bits held and their level. Of two faults on the same key the later decides the bits that both hold. |
| `.status` | `stuck` | The same for the status word. |

A fault of a sensor belongs to what drives the sensor, not to this chip.

## Limits of the model

Every figure is from one unit at room temperature. The functions of the
[words above](#words-without-a-known-effect) are not known. Noise, hysteresis and the
chip's own supply current are not modelled. The chip's temperature is an
[assumption](mk60e5-valves.html#temperatures) and no register shows it.

## Tests

`ctest -L mk60e5`:

| Test | |
| --- | --- |
| `mk60e5_test_asic` | Frames, register file, soft reset, supplies, transceivers, channels, faults, snapshot. |
| `mk60e5_test_asic_monitor` | The chip with the safety monitor: status word, release, over-voltage, reset. |
| `mk60e5_test_driver_sense` | The converter's cycle, every node, the gap, rewriting. |
| `mk60e5_test_pressure_test` | The sequence, both sets of sensors. |
