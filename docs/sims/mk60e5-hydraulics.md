---
title: mk60e5 hydraulics
parent: Simulators
nav_order: 5.9
---

# mk60e5 hydraulics

The brake hydraulics of the MK60E5 control unit, with the car's master cylinder and
calipers: two circuits, twelve valves, two accumulators and a pump. This page has what they
do, where the numbers come from, and what the model in `sims/boards/mk60e5/plant` makes of
them.

`Hydraulics` takes what the actuators did over a step: each proportional valve's mean coil
current, the part of the step each switched valve was open, and the pump motor's speed. It
gives the master's and the calipers' pressures, and with `brake_torque(wheel)` what the
[vehicle](../libs/vehicle_dynamics.html) needs. The coils, the motor and the pressure sensors
are other parts of the board.

There is no hydraulic data of the unit's maker. Most values are fitted to the brake
controller's own model of the same hydraulics, which its software keeps to estimate
pressures. What is called measured was measured by a unit on its own valves, or is marked so.

Volumes are in cm³, pressures in bar above the atmosphere, flows in cm³/s.

## The circuits

The front circuit has the front wheels and the rear circuit the rear wheels. Each is:

```
master --USV--> line --inlet--> caliper --outlet--> LPA --> pump --> line
   \------------HSV----------------------------------------> pump
```

| Part | | Model |
| --- | --- | --- |
| Master | what the driver's foot and the booster make | a pressure, pedal × 160 bar, or given directly. It gives or takes any volume, summed in `master_cm3`. |
| USV | isolation valve, normally open, proportional | an orifice. Energised it holds the line above the master up to what its current holds, and relieves beyond. The master can always feed the line (a check valve). |
| Line | the pipes between USV, inlets and the pump's outlet, with the pump's damper | a linear compliance |
| Inlet | one per wheel, normally open, proportional | flow past the pressure difference its current holds. A caliper above the line returns through the check valve. |
| Outlet | one per wheel, normally closed, switched | flow into the LPA while open |
| LPA | low-pressure accumulator, a spring piston | p = 1.3 + 2.6 V up to 2.5 cm³, then a stop of 500 bar/cm³ |
| HSV | suction valve, normally closed, switched | an orifice from the master to the pump's suction side |
| Pump | a piston pump per circuit on one motor | draws from the LPA first, then from the master through the open HSV. With nothing to draw it delivers nothing. |

## Equations

**Orifices.** q = k Δp / √(|Δp| + 0.2 bar), the square-root law made laminar near zero, with k
in cm³/s per √bar. Through a proportional valve Δp is what is left above its hold.

**Pump.** 3.4 cm³/s per circuit at full motor speed and no load, falling linearly to zero at
630 bar of line pressure. The suction side pulls down to 0.8 bar below the atmosphere, which
with the HSV's orifice limits what comes from the master. The front circuit goes from 0 to
190 bar in about 1.5 s.

**Calipers.** V(p) = take-up · (1 − e^(−p / 10 bar)) + stiffness · p. The take-up is the pads'
clearance and the seals, the stiffness the caliper, hose and pads. The pressure of a volume
is found by Newton's method from the last one.

| Axle | Take-up | Stiffness | At 100 bar | At 190 bar |
| --- | --- | --- | --- | --- |
| Front | 0.30 cm³ | 0.0086 cm³/bar | 1.16 cm³ | 1.93 cm³ |
| Rear | 0.22 cm³ | 0.0047 cm³/bar | 0.69 cm³ | 1.11 cm³ |

That is within 0.04 cm³ of the controller's curves from 4 to 327 bar.

**Line.** It is stiff, so its step is a backward Euler one. The root is bracketed around the
last pressure and closed to 1e-7 bar by the Illinois method, in about 3 to 5 evaluations.

**Conservation.** Per circuit, what the master gave is what calipers, line and LPA hold. A
caliper gives no more than it has: over a sub-step long enough to empty it, what leaves it
through both ways shares what it held. Fluid is made only in a sub-step of that length with the
USV open, which can then take more out of the line than is in it. Found at 0.5 s; at the 100 µs
below it does not happen.

**Time step.** At most 100 µs per sub-step: `step(0.001, ...)` takes 10 by default.

**Brake torque.** 18 N m/bar at the front and 10 at the rear, about 1 g at 90 bar on an E92
M3. The controller reckons with 17.62 and 10.16. It is the most the brake's friction gives;
how the wheel takes it is the vehicle's.

## Parameters

`HydraulicParams::set` sets one value by its key, `set_each` one per valve, axle or wheel,
and `set_curve` a valve's table. Each returns false for a key that does not exist. With
`set`, a key that has several values sets them all.

| Key | Default | | From |
| --- | --- | --- | --- |
| `master_max` | 160 bar | master pressure at pedal 1 | assumed |
| `line_c` | 0.004 cm³/bar | the line's compliance | assumed |
| `k_inlet` | 1.87, 0.82 | inlet orifice, front and rear | the controller's model |
| `k_outlet` | 1.47, 0.91 | outlet orifice, front and rear | the controller's model |
| `k_check` | 3.5 | the inlets' check valves | assumed |
| `k_usv`, `k_hsv` | 8, 10 | the USVs' and HSVs' orifices | assumed |
| `pump_q` | 3.4 cm³/s | the pump's delivery | the controller's model |
| `pump_p_stall` | 630 bar | where it ends | the controller's model: its pump rate falls from 4300 at 0 bar to 2600 at 250 bar |
| `usv_i0`, `usv_gain` | the unit's tables | a linear law in the tables' place, front and rear | |
| `inlet_i0`, `inlet_gain` | the unit's tables | the same per wheel | |
| `usv_curve`, `inlet_curve` | the unit's tables | `[[mA, bar], ...]`, up to 8 points | |
| `brake_torque_nm_per_bar` | 18, 18, 10, 10 | per wheel | the controller's model, within 2 % |

`seat_leak_k`, the calipers' curves and the LPA's spring are fields without a key. The
LPA's spring is the controller's, 1.3 bar from 0.01 cm³ and 5 bar at 1.5 cm³; its capacity of
2.5 cm³ is assumed, as that curve ends at 1.5 cm³.

The constructor throws for values the model cannot run with (a zero compliance, gain or
caliper stiffness), which `unusable()` names.

The inlets and outlets give build and dump rates of 1700 to 2200 bar/s at 100 bar.

## What the valves hold

A proportional valve holds a pressure difference that rises with its coil current. The
defaults are one unit's own valves, as its controller measured them while it was in its car:

| Valve | Current (mA) that holds 0, 20, 50, 90, 140 bar |
| --- | --- |
| Inlet FL | 218, 258, 319, 401, 494 |
| Inlet FR | 190, 244, 325, 406, 492 |
| Inlet RL | 182, 224, 287, 345, 409 |
| Inlet RR | 188, 228, 288, 348, 417 |

| Valve | Current (mA) that holds 0, 10, 20, 40, 60, 80, 120, 170 bar |
| --- | --- |
| USV front | 392, 431, 471, 518, 565, 612, 698, 816 |
| USV rear | 408, 439, 471, 525, 573, 620, 706, 808 |

The USVs' currents were stored in steps of 7.84 mA. The front inlets take about 2 mA/bar and
the rear ones 1.6; the USVs about 4 mA/bar up to 20 bar and 2.4 from there. Between its
points a table is linear, below the first the valve holds nothing, and the last segment goes
on above the last.

The linear law is (i − i₀) / gain. A key for one of its values puts the tables away for its
valves and leaves the other value at its default: 0.15 A and 2 mA/bar for the inlets, 0.4 A
and 4 mA/bar for the USVs. A table can stand for a saturating magnetic circuit, a worn
spring or a kink.

The controller checks its valves' curves when it learns them. For a USV at a pressure p it
accepts an opening current from p + 300 to 1100 + (p − 170) mA and a slope of 2 to
5 mA/bar. It holds a wheel's pressure with 1100 mA and closes an inlet with 1540 mA, which
hold any pressure the circuit reaches.

## Leaks

`seat_leak_k` is a leak of each USV's seat, an orifice between master and line beside the
valve, whatever its current. `injected_seat_leak_k` adds to it, for a leak that comes and
goes; it is part of the state that `save()` stores. A static leak large enough keeps the pump
running to hold 190 bar, so the controller's learning of the USVs' curves never leaves its
build phase. To test a leak during the hold, let it start after the build.

## Why the volumes have to agree with the controller

The controller empties the accumulators by its own count. It adds the outflow it reckons for
each dump and takes off what it thinks the pump delivered. It corrects its wheel pressures
with the measured ones, but not the accumulator's volume. If the hydraulics dump more per
opening, or pump less, than it counts, the accumulator fills to its stop. It then holds the
caliper's pressure, the outlets cannot dump, and the wheel locks.

With calipers of 1.7 times the volume per bar, outlets of 1.7 (front) and 2.75 times (rear)
the coefficient, and a pump at half the delivery, a stop on high friction dumped 3.6 cm³ into
each accumulator where the controller counted 2.3 and 1.7. Its count stayed at 0.4 cm³, the
accumulators reached 2.6, and a front wheel locked from 45 km/h. With the values above the
dumped volumes agree within 10 % at the front and 8 % at the rear, and the accumulators stay
below 1.6 cm³ on high friction and at about 1 cm³ or less on low and split friction. The
pump delivers about 0.8 of the controller's count at 160 bar, as the controller does not take
off the pressure's effect while the brakes are cycling.

## Not modelled

- Temperature: neither the fluid's viscosity nor the discs' heat and fade.
- Pad wear, air in the fluid, and the booster.
- Pressure waves in the pipes, and the calipers' hysteresis.
- The valves' mechanical travel: an outlet is open or closed.
- The pump's pulsation.

## Open questions

- The LPA's real capacity and the pump's real curve are not known.
- The torque gains agree with the controller's numbers, not with a measurement of the car.
  Piston areas, effective radii and pad friction would settle them. They decide, for
  example, whether a hill hold at 23.3 bar stands on a 25 % grade, where the model needs
  23.1 bar.
- The orifices of the USVs, the HSVs and the check valves, and the line's compliance, have no
  source.

## Tests

`mk60e5_test_hydraulics` (label `mk60e5`): the calipers against the controller's points, the
LPA's spring, the pump's exponential charge to its stall pressure and its draining of the
LPA, the square-root law, the series orifices' balance, what each valve holds at its current,
the one-way paths, conservation at every millisecond of a cycling stop and over steps that
empty a caliper, the keys, and a saved state going on as the original does.
