---
title: mk60e5 valves and pump motor
parent: Simulators
nav_order: 5.94
---

# mk60e5 valves and pump motor

The electrical loads of the MK60E5 brake control unit: the fail-safe relay and the rail
behind it, the twelve solenoid valves, the return pump's motor, and how warm they get.
What the valves and the pump do to the brake fluid is on the
[hydraulics page](mk60e5-hydraulics.html), and the registers that command and read them
are on the [ASIC's page](mk60e5-asic.html).

Everything called measured was measured on a unit at room temperature in November and
December 2026, at 13.5 V unless another voltage is given. Most readings were taken every
millisecond through the unit's own ASIC and with a supply that logs its current.

| Model | In `sims/boards/mk60e5/board` |
| --- | --- |
| `Valves` | All of it together, integrated up to the present when something changes or looks. |
| `ValveSupply` | The relay's contact, the rail, the test supply, the rail's converter. |
| `RelayDriverPort` | The command port of the relay's driver. |
| `StageStatus` | The filtered conditions that register 0x2F0 reads. |
| `SolenoidBank`, `current_regulator.h` | The coils and the response of the current regulators. |
| `ValveLatch` | The latch on the SPI, and its read-back. |
| `PumpMotor` | The motor and its path to the battery. |
| `Thermal` | The temperatures of the coils, the ASIC's die and the pump's stage. |

## Wiring

```
battery --[relay contact]--+-- rail --+-- coil -- its low-side driver (twelve of them)
        --[test supply]----+          +-- bleed
battery --[pump's stage]-- pump motor
```

| No. | Valve | Latch bit | Register |
| --- | --- | --- | --- |
| 0 to 3 | Inlet front left, front right, rear left, rear right | 0x008, 0x004, 0x040, 0x080 | setpoint 0x128, 0x120, 0x140, 0x148 |
| 4 to 7 | Outlet, the same order | 0x400, 0x200, 0x100, 0x800 | |
| 8, 9 | Isolation valve (USV) front, rear circuit | 0x002, 0x010 | setpoint 0x118, 0x130 |
| 10, 11 | Suction valve (HSV) front, rear circuit | 0x001, 0x020 | level 0x110, 0x138 |

The inlets and the USVs are open without current and their current is regulated. The
outlets and the HSVs are closed without current and are switched.

A coil is driven while its latch bit is set, the
[safety monitor](mk60e5-power.html#safety-monitor) enables the drivers and, with the
thermal model on, the ASIC's die is not too hot. A regulated one needs a setpoint as
well.

A setpoint counts 51/400 per milliampere, 7.84 mA per count. The read-back in the same
register has two more bits, 1.96 mA per count: the setpoint 0xBF reads 0x2FC, 1498 mA.
Without current it reads 10, on a unit 8 to 11. The unit's read-back changes every 120
to 150 µs.

## Valve latch

The latch is on SPI select 4 with frames of 16 bits. A frame is the new pattern of the
twelve drivers. Its reply is the read-back of the outputs under the pattern before.

| Reply bit | |
| --- | --- |
| 11:0 | 0 while the output's driver is on, 1 while it is off. All 0 while the rail is down, since the outputs follow it. |
| 12 | Always set. |
| 13 | Clear once an output was latched with the rail up, in the reply to the next frame, or once any frame was taken with the rail up, in the replies after it. Set again when the rail goes down or the supply is lost. |

So the reply is 0x3FFF before the first drive, 0x1FFF between drives with the rail up,
and 0x3000 after an outlet on the test supply, which pulls the rail down.

The read-back follows the driver and not the current. On a unit a bit clears within 29
µs of the latch and sets 30 to 60 µs after the release. A regulated valve that is
latched without a setpoint has its driver off and reads 1. An open or a shorted coil and
the monitor's enable are not seen in the read-back. Neither was measured.

Two readings of a unit are not reproduced. Bit 13 is set while a regulated valve is
latched on the test supply (0x3FFD), and at the first latch on the test supply after the
rail was down without a frame. The model sees the rail only when a frame comes and reads
the bit clear.

The model logs a word that sets any of the bits 15:12.

## Relay and rail

### The relay's driver

The driver has a command port of its own, two lines from the microcontroller's port D:
bit 6 is the clock and bit 5 the data. Every fourth rising edge of the clock completes a
command of four bits, the lowest first.

| Command | |
| --- | --- |
| 0x9, 0x0 | Shuts the driver. |
| 0xD | Shuts it and starts a release: during the next four clocks the driver follows the clock line, and with the fourth it is open, whatever the data. |
| 0x7, 0xB, 0xF | Nothing. |
| 0x1, 0x4, 0x5, 0x8, 0xC | Do not open a shut driver. What they do to an open one was not tried; nothing in the model. |
| 0x2, 0x3, 0x6, 0xA, 0xE | Not tried. Nothing in the model, which logs them. |

The four clocks that complete a release are not a command, so a 0x0 there does not shut
the driver. Four clocks with the data line left low after any other command are a 0x0
and do.

The driver is shut from power-on. The shifter is its own: a reset of the microcontroller
in the middle of a command leaves the bits there, and the next clocks complete them.
That a loss of the supply clears them is assumed.

### The relay

The contact closes when all of this holds:

- bit 0 of 0x2F0 was written;
- the monitor enables the outputs;
- the driver is open;
- the driver has not shut while the relay was requested. If it did, the relay stays open
  until 0x2F0 is written with bit 5;
- bit 0 of 0x2F0 does not read set, an
  [unanswered request](mk60e5-asic.html#output-control).

It closes 0.5 ms after the request and opens 0.2 ms after the release. The relay and the
drivers worked alike from 6.5 to 13.5 V; less was not tried.

### The rail

Closed, the contact ties the rail to the battery. Open, the rail is a capacitor that the
test supply charges and that the bleed and every driven coil discharge.

| | Model | |
| --- | --- | --- |
| Capacitance | 2.2 µF | chosen |
| Test supply | 1.2 kΩ from the battery | chosen: 11 mA do not move a valve |
| Bleed | 4.7 kΩ | chosen |
| Path through the relay | 1.76 Ω of each coil's resistance | fitted to the converter's reading with one outlet on the test supply |

With these the test supply brings the rail to 8.1 V in 2.9 ms, one driven valve holds it
at 0.05 V, and after the release it stays below 7 V for 2.2 ms. The test supply works
with the relay's driver shut. In the model it does not need the monitor's enable either.

On the test supply the six switched valves load the rail when they are latched. The six
regulated ones do so only once they have a setpoint.

{: .note }
On a unit the closed rail sags under load. Per ampere the rail's converter falls 20.6
counts with an outlet and 23.2 counts with an inlet driven. The model's rail does not
sag.

### The rail's converter

Register 0x050 is not the rail's voltage above. The channel has its own slow node, which
was fitted to a unit sample by sample.

| | Measured | Model |
| --- | --- | --- |
| Conversion period | 115.0 to 116.0 µs from power-on, 125 µs after 0x100 := 0x00F | 115.5 and 125 µs |
| With everything off | 2 to 4 counts | 3 |
| Relay closed | 1000 counts at 9.996 V; 97 per volt at 6.5 to 9 V | 100 per volt, full scale from 10.2 V |
| Test supply | 96.7 per volt above the floor | the same |
| Rise with the test supply | first change after 30 to 56 µs, τ 0.501 to 0.508 ms | after 45 µs, τ 0.50 ms |
| Fall without it | τ 535 to 545 µs | after 110 µs its drive decays with 100 µs, the node follows with 0.54 ms |
| Leaves full scale after the release, 11 to 16 V | 200, 280, 400, 385 and 410 µs at 11, 12, 13.5, 14.5 and 16 V | 185 to 438 µs |
| One outlet on the test supply | 243, 44, 14, 9, 8, 7 counts after 1 to 6 ms | 7 at the end, same time constant; 34 after 2 ms, where a unit read 39 to 46 |

A read gives the last conversion. Above full scale the node goes on and only the reading
stops at 1023. From 9 to 16 V the model stays within 8 counts or 2 % of the unit, but
for 12 counts at one place of a rise and 18 at the start of the fall at 9 V. How a coil
loads the node with neither supply on was not measured; the model takes the bleed.

## Solenoids

Each is a coil with a resistance and an inductance. Between two changes of its drive the
current is an exponential, integrated exactly.

| | Ω | mH | Pulls in | Drops out | |
| --- | --- | --- | --- | --- | --- |
| Inlet | 6.15 | 29.5 | 0.721 A | 0.37 A | 6.11 to 6.16 Ω. The time constant is 4.45 ms over the first millisecond and 5.1 ms after 1.8 ms. |
| USV | 4.7 | 19.7 | 0.9 A | 0.45 A | 4.6 to 4.9 Ω |
| Outlet | 6.26 | 9.4 to 0.2 A, then 40.7 | 0.35 A | 0.175 A | 2.157 A on the full rail. Time constants 1.5 and 6.5 ms. |
| HSV | 4.64 | 24.6 | 0.9 A | 0.21 A | Time constant 5.3 ms |

The resistances are the supply's power over the square of the current, so they contain
the driver, the relay and the harness and are upper bounds for the coils. Of the pull-in
and drop-out currents only the inlet's pull-in is measured. A valve counts as moved when
the current crosses them; the time an armature travels is not modelled.

| Drive | Current |
| --- | --- |
| Off | Decays through the driver's clamp, 40 V. |
| On, regulated | The [regulator's response](#current-regulators). |
| On, switched | The full rail, an HSV only up to its level. |
| On, the rail without voltage | Decays through the freewheel diode, 0.7 V. |

### Outlets

The pull-in at 0.35 A comes 0.66 ms after the latch. It is chosen: a drive of 0.28 ms
(0.24 A) must not open the valve and one of 1 ms (0.44 A) must.

Trains of pulses, one every 10 ms, drew these mean currents:

| Pulse | 1 ms | 2 ms | 5 ms |
| --- | --- | --- | --- |
| Outlet, unit | 29 mA | 84 mA | 377 mA |
| Outlet, model | 29 mA | 86 mA | 379 mA |
| HSV, unit | 47 mA | 148 mA | 594 mA |
| HSV, model | 41 mA | 145 mA | 645 mA |

{: .warning }
The outlet's rise is in doubt. At 9.5 V the sag of the rail shows a current about 1.5
times the model's: 0.57 A after 1 ms, 0.81 A after 2 ms, flat at 0.92 A from about 2.4
to between 3.7 and 4.8 ms while the armature moves, and 1.5 A by 12 ms. That disagrees
with the pulse trains above. A current probe on the coil would decide it.

### HSV

An HSV has the full rail until its current first reaches its level, and is then held
there. The level is the low byte of 0x110 or 0x138; the current is level × 4 / 505 A.

| Level | Current | |
| --- | --- | --- |
| 0x0E9 | 1.85 A | Reached after 5.5 ms. |
| 0x0D4 | 1.68 A | |
| 0x0A0 | 1.28 A | measured |
| 0x070 | 0.91 A | measured |
| 0x035 | 0.42 A | Taken to hold an open valve open, hence the drop-out at half of it. |

The held current does not follow the supply: at 0x0E9 a unit drew 15.4 to 15.7 W from 10
to 16 V. Without a level, or with one above what the rail can drive, the valve stays
fully on: 2.156 A at 10.0 V and 2.904 A at 13.49 V. The node of the
[driver sense](mk60e5-asic.html#what-a-node-shows) overshoots by 7 % when the level is
reached; the model's current does not.

## Current regulators

The inlets and the USVs hold their setpoint once the ASIC has its
[regulator words](mk60e5-asic.html#regulator-words). How they get there depends on the
valve, the size of the step and the supply. The ripple of the regulator's switching is
not modelled.

The counts in this section are the read-back's upper eight bits, one setpoint count
each.

### An inlet from rest

The rise has the full rail and is the same at every setpoint. Halfway the armature pulls
in: the current stops for a moment at a level that depends on the supply, then climbs
faster.

| Supply | Current at the pull-in | Climb after it |
| --- | --- | --- |
| 10 V | 604 mA after 2.84 ms | 75 counts per ms |
| 12 V | 669 mA after 2.48 ms | 118 |
| 13.5 V | 720 mA after 2.31 ms | 151 |
| 14.5 V | 754 mA after 2.16 ms | 172 |
| 16 V | 804 mA after 2.09 ms | 205 |

At 13.5 V the current then dips until 2.60 ms and passes its maximum again at 2.74 ms;
at 10 V these are 3.27 and 3.51 ms. The model holds 721 mA, 33 mA more for each volt,
for 0.81 ms in place of the creep, the dip and the second rise. The dwell goes with 1/(V
− 3.7 V).

The current goes on past the setpoint until the regulator takes over. That happens on a
clock of 1 ms that starts with the drive: at the first tick at least 0.65 ms after the
crossing, or 0.2 ms after it if the armature has not moved yet. No fixed delay and no
share of the setpoint fits all setpoints.

| Setpoint | Peak on a unit |
| --- | --- |
| 1000 mA (127 counts) | 174 to 177 counts at +5 ms |
| 1400, 1500 mA | 220 to 224 at +6 ms |
| 1600, 1800 mA | 253 to 255, the top of the read-back, at +7 ms |

The rise reads 54, 89, 105, 136, 177 and 223 counts after 1 to 6 ms. At 16 V the top is
reached after 5 ms. At 10 V, 1400 mA peaks with 200 counts at +11 ms and 1600 mA has no
peak. At 1000 mA the overshoot is 24, 37 and 46 % at 10, 13.5 and 16 V. While the rail
drives less than 1.12 times the setpoint the regulator never takes over and the current
goes to V/R.

From the peak the clamp brings the current below the setpoint, by 0, 8.7 and 7.9 % of
the step at 500, 1000 and 1500 mA, and it settles with 1.5 ms.

### A USV from rest

It has the full rail up to the setpoint and then climbs more slowly, with 2 ms, to its
peak 3 to 5 ms after the start. The peak is 4.8, 7.9 and 26 % above the setpoint at 500,
1000 and 1500 mA. It goes with 1/(V − 4.75 V): 15, 9 and 7 % on a unit at 10, 13.5 and
16 V and 1000 mA. At 880 mA it was 11, 7 and 6 %. It settles with 2.6 ms.

### A step up from a held current

From 0.2 A on the armature is in already and there is no dwell.

| | Overshoot, of the step to 880 and 1500 mA | |
| --- | --- | --- |
| Inlet | 21 and 23 % | Dips 0 and 12 % below. |
| USV | 8 and 19 % | The full rail to 68 % of the step, then a climb with 1 ms. |

The front USV alone stalls for 1.2 ms at 84 % of a step of up to 600 mA. From 400 to 880
mA it read 101, 103, 112 and 116 counts after 1 to 4 ms where the rear one read 98, 110,
115 and 116.

### A step down

An inlet's driver switches off, the current decays with 1.85 ms, and the read-back keeps
its last reading meanwhile. At a little below the new setpoint, 12 % of the step, the
regulator starts again and settles within a millisecond. The read-back of a unit stood
still for 2.95, 2.49, 2.23 and 1.96 ms on steps to 220, 275, 330 and 392 mA.

A USV falls in three stages whatever the setpoint: with 2.15 ms for 0.32 ms, toward 250
mA with 4.4 ms, and from 322 mA down with 29 ms. It settles from 8 % of the step below
the setpoint. The model is within a count of a unit down to 322 mA; that the last stage
goes on as it began is assumed.

### Small inlet setpoints

An inlet has a least current. Any setpoint below it that is not nearly 0 holds that.

| Supply | Least current |
| --- | --- |
| 12 V | 80 mA |
| 13.5 V | 106 mA |
| 14.5 V | 121 mA |
| 16 V | 143 mA |

The model takes 106 mA × (V − 6.64 V) / 6.86 V. At 10 V the setpoint 63 mA holds its own
value. After a step down to such a setpoint the driver is off for 3.3 ms for a step of
390 mA, 3.5 for 743 and 4.2 for 990; runs of one step differ by up to 1 ms. On a unit
4.43 ± 0.50 ms passed until the current was below the least one. It then starts again at
125 to 159 mA and sinks to the least current over 5 to 20 ms. This hump is not modelled.

Below 59 mA (55 mA is off, 63 mA is not) the driver stays off. The current is gone, but
the read-back keeps its last reading for good.

{: .warning }
So an inlet's read-back does not prove that current flows. A setpoint of 0 with the
latch bit still set does read as no current at once.

### Without the regulator words

The current rises to 0.855 (inlets) or 0.89 (USVs) of the setpoint and holds there for a
time that falls with the setpoint. Then it drops most of the way and decays with 8 ms to
a floor, which lasts until the drive ends. A new drive starts the hold again.

| Setpoint | Inlet holds | USV holds |
| --- | --- | --- |
| 500 mA | 27.8 ms | 38.7 ms |
| 1000 mA | 8.5 ms | 13.8 ms |
| 1500 mA | | 4.3 ms |
| Floor | 102 mA (13 counts) | 157 mA (20 counts) |

### Known differences

| | Unit | Model |
| --- | --- | --- |
| Inlet from rest, after 4 and 5 ms | 133 to 137 and 174 to 179 counts | 144 and 183 |
| The regulator's take-over | | 0.15 to 0.2 ms later; a millisecond earlier for 1490 mA at 12 V and 1400 mA at 10 V, there with 194 counts for 200 |
| Inlet, 1600 mA at 10 V | 199 to 200 counts after 11 ms, 207 by 14 ms | 207 after 11 ms |
| USV, 500 mA, after 1 ms | 52 | 63 |
| A detuned USV's peak | 233 after 3 ms | 166 |
| Unconfigured inlet at 1000 mA | creeps from 101 to 109 over 4 to 7 ms | 108 from 4 ms |
| Unconfigured USV at 1500 mA, first millisecond of the decay | 108 | 120 |
| Outlet's resistance at other supplies | 6.0 to 6.1 Ω | 6.26 Ω |

A detuned USV's read-back swings as [measured](mk60e5-asic.html#regulator-words); its
current in the model is the setpoint's.

## Pump motor

The motor runs from the battery through a stage of its own, not from the rail. It is
driven while bits 2 and 7 of 0x2F0 are set and the monitor enables it. No pin of the
microcontroller's timers takes part.

| | Model | |
| --- | --- | --- |
| Motor's resistance | 0.32 Ω | measured: 5.71 V at the terminal with 17.69 A |
| Path inside the unit | 0.048 Ω | measured: a locked rotor's terminal is at 0.85 to 0.885 of the battery |
| Speed | 50 ms up, 300 ms down | assumed |
| Back-EMF at full speed | 11.07 V undriven, the battery's voltage driven | assumed |
| Filter of the terminal's channel | 0.74 ms | measured: 0.72 to 0.76 ms |
| Shorted terminals | 0.03 Ω | assumed |

The stall figures are from five runs with the supply limited to 12, 15 and 18 A. The
battery and the harness of a car are not in the model: its battery is ideal.

Register 0x098 reads the terminal with 66.5 counts per volt.

| At 13.5 V | Terminal | Counts |
| --- | --- | --- |
| Driven, turning at full speed | 13.5 V | 898; measured 891 to 898 |
| Driven, locked or starting | 11.7 V | 780 |
| Driven, shorted | 5.2 V | 345 |
| Running down | 11.07 V × speed | up to 736 |
| At rest | | 8 |

At rest it reads 0.617 counts per volt of the battery: 5 to 6 at 9 V, 8 at 13.5 V, 10 at
16 V. After pulses against a locked rotor a unit read 0 there; that is not modelled.

The motor draws about 37 A as it starts. A locked rotor draws the same, so no limit on
the current that lets the motor start can find one, and no register reports it. The
related MK 100 is specified with 75 A for 50 ms. Whether the real stage switches a
locked rotor off after a time is not known. In the model it does so only by its
[temperature](#temperatures), after about 17 s.

{: .warning }
On a bench a start can take the supply down with it. With the supply limited to 18 A a
drive of 10 ms reset the unit.

Bit 2 of port A is the microcontroller's input from the motor. It read 1 at rest and
every 20 µs through stalls of 4 and 5 ms. What it reads with a running motor is not
known. The model holds it at 1.

## Temperatures

Off until `start_thermal(ambient)`. Each is one node that the RMS current heats and the
ambient cools.

| | K/W | J/K | Heat | Shuts off |
| --- | --- | --- | --- | --- |
| Coil | 8 | 12.5 | I²R | |
| ASIC's die | 30 | 0.5 | 0.3 W, and 0.2 Ω for each driver | every valve at 170 °C, until 150 °C |
| Pump's stage | 15 | 1 | 5 mΩ | the pump at 175 °C, until 155 °C |

Only the coil is measured: an inlet held at 1600 mA (15.9 W) for 55 s, then 19 short
pulses while it cooled. Its resistance rose by 23 %, 60 K, at 1.17 K/s at first and 0.98
K/s at the end.

| After the end | 4 s | 34 s | 64 s | 94 s | 124 s | 154 s | 184 s |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Still warmer by | 58.6 K | 45.9 K | 38.6 K | 33.7 K | 29.7 K | 26.2 K | 24.1 K |

One node fits the run within 1.0 K rms. A second one behind it, 12 J/K and 6 K/W for the
first, fits within 0.66 K: the hydraulic block warms too. The model leaves that out and
has 10 K where 24 K were left. The coil's resistance follows its temperature with 0.39 %
per kelvin from 20 °C. An outlet's current fell by 0.7 % within 0.9 s.

The figures of the die and of the stage, and that they shut off at all, are assumptions.
In a minute of ABS braking downhill the die gets 10 to 20 K warmer than the unit, and
peaks at 147 to 156 °C at an ambient of 105 °C. The related TPIC7218-Q1 switches its
external pump transistor off by the voltage across it, 0.56 to 1.04 ms after it passes a
threshold that a resistor sets, and not by temperature.

## Faults

Under the prefix that each part is given:

| Point | Effect | |
| --- | --- | --- |
| Valves, `.coil[n]` | `open` | No current. |
| | `short` | The low side is shorted: the full rail whatever the drive. |
| | `resistance` | `level` ohms in series, such as a corroded pin. |
| Valves, `.relay` | `open`, `stuck` | The contact never closes, or is welded. |
| Valves, `.pump` | `stall` | The rotor is locked. It stands at once. |
| | `short` | The motor's terminals are shorted. It does not turn. |
| | `run_on` | The stage's switch conducts whatever the drive and the monitor say. |
| | `disconnected` | No current, and the motor does not turn. |
| Latch, `.readback` | `stuck`, `flip` | Bits of the read-back are held or inverted. The outputs are not affected. |

## Open questions

- Whether a latch word that is left set drives an outlet until the monitor drops the
  drivers.
- The shape of the outlet's rise, and the current of the HSVs during theirs.
- Whether the stage protects itself against a locked rotor, and the terminal of a
  running motor on a car's battery.

## Tests

`ctest -L mk60e5`:

| Test | |
| --- | --- |
| `mk60e5_test_valves` | Relay, driver port, latch and its read-back, stage's status, faults, snapshot. |
| `mk60e5_test_valve_supply` | Contact, rail, test supply, the rail's converter. |
| `mk60e5_test_coils` | Every coil and regulator response against the measured samples. |
| `mk60e5_test_pump_motor` | Speed, currents, terminal, faults. |
| `mk60e5_test_thermal` | Heating, cooling, the two shutdowns. |
