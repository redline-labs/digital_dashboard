---
title: mk60e5 car
parent: Simulators
nav_order: 5.89
---

# mk60e5 car

## Overview

[mk60e5_sim](mk60e5.html) puts a whole car around the brake controller, because its
firmware checks what it is told. It compares the wheels with each other, the yaw rate
with the steering and the pressures with the valves it drives, and it expects the
frames of the other ECUs. This page is about that car: what the driver
can do, what the engine makes of the unit's requests, which frames the other ECUs
send, what the sensors give, and what the unit's EEPROM holds.

| Part | Code |
|---|---|
| The car and its timing | `Car`, `top/car.h` |
| The frames of the other ECUs | `top/car_frames.h` |
| Engine, its control unit, gearbox | `EngineControl`, `top/engine_control.h` |
| Yaw-rate and steering-angle sensors | `SensorCluster`, `SteeringAngleSensor`, `top/chassis_sensors.h` |
| Brake circuits | [hydraulics](mk60e5-hydraulics.html) |
| Body, tyres, engine curve | [vehicle_dynamics](../libs/vehicle_dynamics.html), the E92 M3 preset |

## Time

The car does three things at times of their own. Where they fall together they happen
in this order:

| What | When | What it does |
|---|---|---|
| Tick | every 100 µs | The brakes and then the body move over the 100 µs that have passed, with the valves' currents and the pump's speed in them. The sensors follow. |
| Step | every 1 ms | Supply, switches, engine, and the driver's inputs for the ticks to come. |
| Frame | by its period | One of the other ECUs sends. |

An input that is set goes from its old value to the new one over the millisecond after
the next step, so a step of the brake pedal is a ramp of 1 ms. Gear and reverse change
at its beginning.

A sensor cannot wait for the next tick. Between two, the wheel speeds and the
pressures go on as they went between the last two.

The same inputs at the same times give the same run, on every CPU engine. The car is
in the debugger's snapshots, its inputs included. If a wheel speed, a pressure or the
yaw rate is no longer a number, the run ends with a message that says which.

## The driver

The brake pedal sets the pressure of the master cylinder, from 0 to 160 bar. The
steering is an angle of the wheel, with no driver behind it who would correct.

`driver.cruise` holds a speed: while the brake is not pressed the throttle opens by 0.3
for each m/s that is missing. It closes when the faster rear wheel turns more than 8 %
and 0.5 m/s faster than the car goes. It never brakes, and it works in reverse too.

## Engine and gearbox

The engine's curves and the gear ratios are the
[preset's](../libs/vehicle_dynamics-driveline.html#engine-and-gearbox). The gear follows
the car's speed, up at 4500 rpm and down at 2500 rpm. While the driver brakes it does
not shift down: on a slippery road first gear's drag would hold the rear wheels in slip.
Below idle speed a slipping clutch holds the engine at 750 rpm. There is no idle
controller, and a wheel that spins freely takes the engine to its rev limiter.

Reverse uses first gear's ratio.

### Torque requests

The unit asks the engine for a torque in `0x0B6`, about every 20 ms:

| Bits | Meaning |
|---|---|
| bytes 1 (high half) and 2 | Torque for the ignition path, signed 12 bits, 0.5 N m. `0x800`: none, and the air path's is taken. |
| bytes 3 and 4 (low half) | Torque for the air path, the same way. `0x800`: no request at all. |
| 36, 37 | 1: a single request, which raises the torque. 2: a pair, which lowers it. 0 and 3: none. |

The model takes a frame only if its checksum is right and its alive counter has moved.
A request acts after a dead time of 20 ms, and the air path follows with a lag of
150 ms. A pair caps the air path and cuts the ignition below it at once, down to the
drag of the closed throttle and no further. A single request raises the air path's
target above the drag, for rear wheels that are dragged when the driver lifts on ice.
After 100 ms without a valid frame, five periods, the request is dropped. That time is
assumed.

### What the engine reports

| Frame | Content |
|---|---|
| `0x0A8` | The torque delivered, signed 12 bits of 0.5 N m in byte 1 (high half) and byte 2. |
| `0x0A9` | The drag torque, signed 12 bits in byte 2 and the low half of byte 3. That it is the least torque the engine can make is assumed. |
| `0x0AA` | The driver's wish in the same place as `0x0A8`, the pedal in byte 3 (0 to 254), the engine speed in bytes 4 and 5 in 0.25 rpm. |

The wish is what the pedal asks for before the unit's request. Two sources support
that reading. In [logs of an E65](https://github.com/HeinrichG-V12/E65_ReverseEngineering/blob/main/docs/0x0AA.md)
it follows the pedal with the engine stopped and runs about two frames ahead of the
delivered torque. MaxxECU's page on the
[E92's DCT](https://www.maxxecu.com/webhelp/advanced-bmw_dct-can_protocol.html) calls it
the driver's choice. A frame of zeros on `0x0A9` tells the unit that the engine has no
drag.

The status and mode fields of these frames stay 0. A log of a real engine control unit
would say what belongs there. The gearbox's `0x0BA` is constant and reports neither the
gear nor reverse.

## The other ECUs

These are all the frames the car sends. `first` is the time of the first one after the
start, and keeps them from falling together.

On PT-CAN:

| Frame | Sender | Bytes | Period, first (ms) | Content |
|---|---|---|---|---|
| `0x0A8`, `0x0A9`, `0x0AA` | `dme` | 8 | 10; 0, 1, 2 | The engine, above. |
| `0x0BA` | `gearbox` | 8 | 20; 3 | Constant, `03` in byte 0. |
| `0x130` | `cas` | 5 | 100; 4 | Terminal status, `45 42 21 8F`. With the ignition off the low half of byte 0 is 0. |
| `0x308` | `others` | 3 | 100; 5 | Constant, `55 05` in bytes 1 and 2. |
| `0x399` | `others` | 5 | 100; 6 | Counter and checksum only. |
| `0x0AC`, `0x0B4`, `0x0D5` | `others` | 8, 8, 6 | 20; 8, 9, 11 | Zeros. |
| `0x1B4` | `others` | 8 | 100; 12 | Zeros. |
| `0x310` | `others` | 7 | 1000; 13 | Zeros. A car has the outside temperature and the clock here. |
| `0x330`, `0x2E4`, `0x226` | `others` | 8, 2, 5 | 1000; 14, 15, 16 | Zeros. |
| `0x3B0` | `others` | 2 | 1000; 17 | `01` in byte 0. |
| `0x380` | `others` | 7 | 500; 18 | The last seven characters of the VIN, `AB12345`. |

On F-CAN:

| Frame | Sender | Bytes | Period, first (ms) | Content |
|---|---|---|---|---|
| `0x0CD` | `sensor_cluster` | 8 | 10; 500 | Yaw rate and lateral acceleration. |
| `0x0D1` | `sensor_cluster` | 8 | 10; 501 | Longitudinal acceleration. |
| `0x0D4` | `sensor_cluster` | 8 | 10; 502 | The answer to a self-test. |
| `0x0C9` | `steer_sensor` | 8 | 10; 503 | Steering angle. |

`others` are the ECUs of frames whose sender is not known. With the ignition off only
`0x130`, `0x380` and `0x0C9` go on. The cluster follows its own supply, which the unit
switches.

### Counters and checksums

Most frames have an alive counter and a checksum, and the unit checks both.
BMW has three kinds of checksum in these frames:

| Kind | In | How |
|---|---|---|
| Sum of 8 bits | `0x0A8`, `0x0A9`, `0x0AA` (byte 0), `0x0BA` (byte 5) | The identifier and the bytes added up, with the carries added in and the checksum's own byte as 0. |
| Sum of 4 bits | `0x130`, `0x308`, `0x399` | The two halves of that sum added. |
| CRC-8 SAE J1850 | `0x0CD`, `0x0D1`, `0x0D4` (byte 7) | Over bytes 0 to 6: polynomial `0x1D`, start and final XOR `0xFF`. |

The counters run from 0 to 14 and never send 15, as a log of an E90's PT-CAN has it for
the DME, the gearbox and the CAS, and one of an E92 M3's K-CAN for `0x399`. The
cluster's are taken to run to 15. That range, and those of `0x308` and `0x0C9`, have not
been captured; a log of a car would settle them.

### When something else sends them

A real ECU on the bus, or another simulation, sends the same identifiers as the car
here. Two nodes that send one identifier disturb each other, and a receiver sees two
alive counters. So each ECU's frames can be switched off:

```bash
build/sims/app/sim serve mk60e5 --image unit.0pa --without dme,gearbox
```

`send.dme` and the like do the same while it runs, and `Car::set_sending()` in C++. The
switch is for the frames alone. The simulated engine still drives the car and still
obeys `0x0B6` with `dme` off.

The car reads the unit's frames and nobody else's. An engine control unit on the bus
therefore changes what the unit believes of the engine, and does not move the car.

{: .tip }
To put a real sensor cluster or steering-angle sensor on F-CAN, name the bus in the
[configuration](mk60e5.html#configuration) as well. It is off by default.

On the bus each ECU is a transmitter with its own error counter, and for `others` each
identifier is. Errors on one ECU's frames do not silence another's.

## Sensors

### Wheel speed

Each wheel has an active Hall sensor at a ring of 48 teeth, which gives two edges a
tooth. The model's wheels have a circumference of 1.990 m for the sensors. It is chosen
so that the firmware that was tried reads the car's speed, and is not the
[tyre's rolling radius](../libs/vehicle_dynamics.html#the-e92-m3-preset). Below 0.05 km/h there
are no edges.

The sensors also tell the direction of rotation, in the widths of their pulses. The
ASIC decodes it: a status register for each wheel has bit 3 for a valid direction and
bit 4 for the direction itself.

| Wheel | Status register |
|---|---|
| Front left | 0x2A0 |
| Front right | 0x2B0 |
| Rear left | 0x2B8 |
| Rear right | 0x2A8 |

On the right side of the car bit 4 is 1 when it goes forward, and on the left side 0,
because the sensors there are mounted as mirror images. This was not measured. A wheel
at rest keeps its last direction.

Register 0x290 has two fault bits for each sensor and is 0 in the model. A unit without
sensors reads 0x055 there, and 0 in register 0x2C0, which the model has at 0x0F8. What a
unit reads with sensors connected was not measured.

The inputs for the pads' wear read 0, which is a sensor that is connected and not worn.
On a unit with nothing there they read 1023.

### Pressure

The master cylinder and each caliper have a sensor with two outputs in proportion to
its supply, the second one inverted. The ASIC converts them to 10 bits.

| Sensor | First output | Inverted output |
|---|---|---|
| Master cylinder | 0x078 | 0x0E0 |
| Front left | 0x088 | 0x080 |
| Front right | 0x0C0 | 0x070 |
| Rear left | 0x058 | 0x0D0 |
| Rear right | 0x068 | 0x0B8 |

At 0 bar the first output is at a tenth of the scale and the inverted one at nine
tenths, and a bar is about 4.2 counts. A unit at rest read 103 to 106 on the first
outputs and 919 to 921 on the inverted ones. The sensor and its channel together may lag
by 2.2 ms at most; the model has no lag.

From power-on on, the inverted output is interrupted by a test sequence: a high level,
a low one, a reference, and then the pressure for the rest of a period.

| | Model | Measured on a unit, November 2026 |
|---|---|---|
| Period | 260 ms, all sensors in step | 263.56, 262.03, 264.75, 269.43 and 265.53 ms |
| First high level | at power-on | 170 to 175 ms after power-on |
| High, low, reference | 40, 30 and 40 ms | 37 to 39 ms each, 14.2 % of the sensor's period |
| Levels | 1006, 21, 617 | reference 603 to 625 |
| Edges | steps | exponential, time constant 2.4 ms |

The periods are those of the master cylinder, front left, front right, rear left and
rear right. They were sampled every 115.5 µs. The sequences start together at power-on
and then drift apart. The reference differed from day to day on the same unit, as a
temperature would: on one day it was 610 for the master cylinder and 623 to 624 for the
wheels.

`PressureTest::unit_sensors()` has the measured values, and `Asic::set_test_pulse()`
takes them. There is no option for it.

### Yaw rate and acceleration

The cluster is on F-CAN and gets its supply from the unit, through port pin D0. Its
first frame comes 200 ms after that.

| Value | Where | Scale |
|---|---|---|
| Yaw rate | `0x0CD`, bytes 0 and 1 | 20000 counts per rad/s, right positive |
| Lateral acceleration | `0x0CD`, bytes 4 and 5 | 1/1000 g, right positive |
| Longitudinal acceleration | `0x0D1`, bytes 4 and 5 | 1/1000 g |

They are little-endian and signed. The scales are of low confidence.

The unit asks for a self-test in byte 0 of `0x080`, with bit 0 for the yaw rate and bit 1
for the accelerations. The cluster starts one when the bit rises. It acknowledges in
`0x0D4` and meanwhile adds an offset to what it measures. Counted in frames of `0x0CD`:

| Test | Length | Acknowledged | Offset |
|---|---|---|---|
| Yaw rate | 30 | frames 2 to 28, byte 1 of `0x0D4` is `88` | `0x2000` in the same frames |
| Accelerations | 14 | frames 2 to 12, byte 0 of `0x0D4` is `80` | `0x900` in frames 3 to 10 |

### Steering angle

`0x0C9` carries the angle in every frame, at 0.0442 degrees a count, and the rest in
turns. The high half of byte 5 counts from 0 to 12 and says what the frame has besides:

| Part | Content |
|---|---|
| 0, 1 | The sensor's identity, `12 34 56 78`. The unit compares it with its EEPROM. |
| 2 | Status, `00 FF`. |
| 11 | The rate at which the wheel turns. |

Byte 4 has a check field that is never 0 and changes with each frame. With a field that
stands still the unit holds the last angle. The sequence a real sensor sends is not
known.

## The EEPROM of a unit in a car

Without `--eeprom` the unit starts with the EEPROM of one that was programmed, coded and
taught at the end of the line. The firmware keeps its values complemented, so that an
erased cell reads 0; the addresses below are the cells'. `board/eeprom_image.cpp` starts
from the defaults that come with a programming file and adds:

| Cells | Content | Without it |
|---|---|---|
| from 0x281 | Opening curves of the two USVs | The firmware divides by zero. |
| from 0x2A3 | Currents of the four inlet valves at 0, 20, 50, 90 and 140 bar | The inlets are driven with 8 to 100 mA, which does nothing, and within a dozen brakings the unit reports faulty coils. |
| 0x182 | The brakes' temperatures, cold | The brakes are taken to be hot for many minutes, and a spinning wheel is not braked. |
| 0x12C | Pads, new | |
| 0x0EB | The end of the VIN, `AB12345` | The unit takes itself to be in the wrong car. |
| 0x0F5 | The steering-angle sensor's identity | The unit finds another sensor than the one it was taught. |
| 0x14E, 0x160 | The mark of valid sensor offsets, and the offsets, 0 | |
| 0x44B | The checksum of a coding of zeros: manual gearbox, no options | |
| 0x510 | Data of the tyre-pressure warning | |

The valves' curves were learned by the firmware itself, with its own end-of-line routine
run on the simulated car at rest. They lie 3 to 8 mA above the currents that the model's
valves need. The rear left inlet's first two points came out 10 to 20 mA lower in
some runs.

{: .warning }
With the EEPROM of a real unit the VIN and the sensor's identity do not match what the
simulated car sends. The frames are fixed. Write `AB12345` and
`12 34 56 78` into a copy of the image, complemented, or switch the senders off and send
your own. The valves' currents in it also belong to that unit's valves and not to the
model's.

## What is missing

The unit's tyre-pressure warning wants an outside temperature and a clock, and `0x310`
has neither. Nothing wipes, rains or opens a door. The road has a slope and a friction
under each wheel, and no bumps. The driver cannot steer towards a heading, so on a road
with different friction left and right nobody corrects the pull unless an agent does.

The parameters of the body, the brakes and the sensors' rings are in `CarConfig`, which
only C++ can change.

## Tests

`mk60e5_test_car_ecus` has the frames, their checksums, the engine and the sensors on
their own. `mk60e5_test_car` runs the car around a unit with an idle program.
