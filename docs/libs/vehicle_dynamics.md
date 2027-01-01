---
title: vehicle_dynamics
parent: Libraries
---

# vehicle_dynamics

## Overview

A car on four tyres for closed-loop simulation. The body moves in the plane
(longitudinal speed, lateral speed, yaw rate) with its roll, pitch and load transfer;
each wheel spins on its own, with its own load, friction, slip and slip angle; the rear
axle has a differential; the steering has a variable ratio; a trailer can hang on the tow
hitch. The tyres are Pacejka's Magic Formula with a transient carcass, so the model is
right down to rest: no speed switches anything off.

The caller gives the drive torque, the steering angle, the friction torque each brake can
give, and the road. What makes the brake torque (pressure, pads) and the drive torque (an
engine, a gearbox, a driver) is the caller's. The library has no bus types, no clock and
no randomness: the same inputs give the same states to the bit.

The [vehicle_estimator](vehicle_estimator.html) estimates a car's motion from sensors and
shares no code with this library. The MK60E5 brake unit's
[hydraulics](../sims/mk60e5-hydraulics.html) are one source of brake torques.

Two more pages: the [tyres](vehicle_dynamics-tyres.html), and the
[driveline and trailer](vehicle_dynamics-driveline.html).

## Public headers

| Header | |
| --- | --- |
| `vehicle_dynamics/vehicle.h` | `Vehicle`: `init`, `step`, `state`, `set_state`, `wheel_loads`. |
| `vehicle_dynamics/state.h` | `VehicleState` (body, wheels, tyres, driveline, trailer) and `VehicleInputs`. |
| `vehicle_dynamics/parameters.h` | `VehicleParams` and `TrailerParams`, their setters by name, `unusable()`. |
| `vehicle_dynamics/presets.h` | `e92_m3()`, the one car there is. |
| `vehicle_dynamics/engine.h` | `EngineParams`: full load, overrun, rev limiter, gear ratios. |
| `vehicle_dynamics/steering.h` | `SteeringRatioCurve`. |
| `vehicle_dynamics/rear_axle.h` | The differential's sub-step as an exact friction solution. |
| `vehicle_dynamics/physics_check.h` | `PhysicsCheck`: whether a step used more friction than there is, or made energy. |
| `vehicle_dynamics/wheels.h` | `Wheel`, `PerWheel`, in the order FL, FR, RL, RR. |
| `vehicle_dynamics/magic_formula.h`, `tyre_transient.h`, `tyre_coefficients.h` | The tyre alone. |
| `vehicle_dynamics/tyre_catalogue.h`, `tir_file.h`, `tir_format.h` | The built-in tyres, and reading and writing `.tir` files. |

## Using it

Link the CMake target `vehicle_dynamics`.

```cpp
vehicle_dynamics::VehicleParams params = vehicle_dynamics::e92_m3();
params.set_vehicle("mass_kg", 1800);

vehicle_dynamics::Vehicle car(params);   // throws std::invalid_argument if params.unusable()
car.init(100);                           // km/h, straight ahead

vehicle_dynamics::VehicleInputs in;
in.drive_torque_nm = 0;
in.brake_torque_nm = {{1800, 1800, 1000, 1000}};
in.mu[vehicle_dynamics::Wheel::FL] = 0.2;
car.step(0.001, in);                     // 1 ms in 10 sub-steps
car.step(0.0001, in, 1);                 // 100 us in one
```

A default-constructed `VehicleParams` is no car; `unusable()` says what it lacks. Every
parameter can be set by its name with `set_vehicle`, `set_vehicle_each` (the gear ratios)
and `set_vehicle_curve` (`full_load`, `steering_ratio`), which return false for a key that
does not exist or a curve that is out of order or too long. `unusable()` names the first
value the model cannot run with, such as a negative inertia or a zero it divides by.

`state()` is everything a run depends on besides the parameters: plain doubles that can be
copied, compared as bytes, stored, and given to another `Vehicle`, which goes on exactly as
the first does.

The axes are x forward, y to the left, yaw to the left. Roll is positive towards the right
(the outside of a left curve), pitch is positive nose down. Steering is positive to the
left. A slope is rise over run, positive uphill.

## The E92 M3 preset

| Value | Key | `e92_m3()` | From |
| --- | --- | --- | --- |
| Mass | `mass_kg` | 1731 kg | the brake controller's own model of the car |
| Yaw inertia | `yaw_inertia_kgm2` | 3006 kg m² | same |
| Wheelbase | `wheelbase_m` | 2.76 m | same |
| Centre of gravity behind the front axle | `cg_to_front_axle_m` | 1.370 m | same |
| Tracks, front and rear | `track_front_m`, `track_rear_m` | 1.575, 1.573 m | same |
| Centre of gravity's height | `cg_height_m` | 0.532 m | same; its unit, mm, follows from the arithmetic with the mass |
| Steering ratio | `steering_ratio` | 15.90 to 12.45 | same |
| Rolling radius | `tyre_radius_m` | 0.33 m | same |
| Wheel inertia | `wheel_inertia_kgm2` | 1.2 kg m² | assumed |
| Drive torque at throttle 1, without an engine | `max_drive_torque_nm` | 2400 N m | assumed |
| Roll stiffness at the front | `roll_stiffness_front_share` | 0.58 | typical |
| Roll and pitch gradients | `roll_gradient_deg_per_g`, `pitch_gradient_deg_per_g` | 3.5, 1.5 °/g | typical |
| Roll spring | `roll_frequency_hz`, `roll_damping_ratio` | 1.8 Hz, 0.45 | typical |
| Pitch spring | `pitch_frequency_hz`, `pitch_damping_ratio` | 1.6 Hz, 0.45 | typical |
| Roll centres, front and rear | `roll_centre_height_front_m`, `roll_centre_height_rear_m` | 0.06, 0.10 m | typical |
| Anti-pitch share | `anti_pitch_share` | 0.25 | typical |
| Camber, and its change with roll | `camber_front_deg`, `camber_rear_deg`, `camber_per_roll_front`, `camber_per_roll_rear` | 0 | not known |
| Drag area | `drag_area_m2` | 0.68 m² | c_d 0.31 on about 2.2 m² |
| Air density | `air_density_kg_m3` | 1.2 kg/m³ | |
| Downforce areas | `downforce_area_front_m2`, `downforce_area_rear_m2` | 0 | the car makes next to none |
| Rolling resistance | `rolling_resistance` | 0.012 of the load | typical |
| Differential lock | `lsd_locking_nm_per_rad_s`, `lsd_max_nm` | 20 N m per rad/s, 1500 N m | a guess |
| Tow hitch behind the centre of gravity | `hitch_behind_cg_m` | 2.46 m | 1.07 m behind the rear axle |
| Tow hitch's height | `hitch_height_m` | 0.40 m | UN R55 Annex 7: 350 to 420 mm, laden |

"The brake controller's own model" is the single-track model that the car's stability
control runs, as coded for this car. Nothing here was measured on a car.

The tyres' values are on the [tyres' page](vehicle_dynamics-tyres.html#the-built-in-tyres),
the engine's, gearbox's and trailer's on the
[driveline's](vehicle_dynamics-driveline.html).

The axles' cornering stiffnesses at the static loads and 100 km/h are 162,322 N/rad at the
front and 274,252 N/rad at the rear. Their ratio is the controller's; the unit of its
numbers is not known, so the scale was fitted: with a constant steering ratio of 15, the
steady yaw rate followed the controller's own yaw target within a few percent in a slow
ramp-steer from 1.5 to 4.5 m/s² at 60, 100 and 140 km/h. The variable ratio turns the road
wheels about 5 % less at those angles, and the tyres were not refitted to it. In the same
manoeuvre the yaw rate the controller measures is then 1.03 to 1.26 of its target for this
car's coding, rising with the speed (1.08 to 1.31 at ratio 15), and 0.95 to 1.02 for an
uncoded unit's (1.00 to 1.06).

With these stiffnesses C_f and C_r the understeer gradient
K = m / L · (l_r / C_f − l_f / C_r) is 2.24·10⁻³ rad per m/s², and the characteristic speed
√(L / K) about 126 km/h. The controller's models for its other cars span 105 to 142 km/h.

## How it works

### Body

- Front wheel angle: δ = hand-wheel angle / ratio at that angle.
- Slip angles: α = δ − atan((v_y + l_f r) / |v_x,wheel|) at the front,
  −atan((v_y − l_r r) / |v_x,wheel|) at the rear, with v_x,wheel including ± r · track / 2.
- Longitudinally: the four tyres' forces, less the drag and gravity on the slope. The
  tyres' forces carry the rolling resistance, which is a moment on each wheel.
- Laterally: the four tyres' side forces.
- Yaw: each side force times its axle's distance from the centre of gravity, and each
  longitudinal force times half the track.

The lateral and yaw states run at every speed. The car may slide sideways, spin, and roll
backwards; the slip angle is taken against the wheel's unsigned rolling speed, so the side
force always opposes the slide.

### Steering

The preset's rack:

| Hand wheel | Ratio |
| --- | --- |
| 0° | 15.90 |
| 99.5° | 15.48 |
| 225.0° | 14.15 |
| 474.1° | 12.45 |

The ratio is linear in the angle's magnitude between the points and held beyond the last.
The road-wheel angle is θ / i(|θ|), not the integral of dθ / i(θ), because the controller's
model applies its curve that way and the two should see one angle. At 450° the road wheels
stand at 35.7° (12.61:1), against 30° at a constant 15. The E90 saloon's curve runs from
15.90 at the centre to 12.59 at 478°. A curve of one point is a constant ratio.

### Wheels

J dω/dt = T_drive − T_brake − T_roll − F_x R.

Brake torque and the rolling resistance's moment, T_roll = f_r F_z R, are friction: they act
against the wheel's turn, hold it at rest with anything up to their size, and never turn it
back. The drive torque reaches the rear wheels through the
[differential](vehicle_dynamics-driveline.html#differential).

Slip is (ω R − v) / |v|, with v the ground speed along the wheel's plane, steer angle and
yaw rate included. The tyre takes the slip velocity ω R − v itself, so nothing in the model
divides by the speed. The slip reported in `TyreState::slip` is held within ±1000, as a
wheel turning at rest has an unbounded one.

### Load transfer

Roll and pitch are two damped springs, φ̈ = ω² (φ_steady − φ) − 2 ζ ω φ̇. The steady angle is
the gradient times a_y / g towards the outside, or a_x / g nose down when braking, with a_x
the specific force along the road, so that gravity on a slope moves load too. With the
preset's damping a step overshoots by about 20 %.

The load moves in two parts:

| | At once, through the suspension's geometry | With the body, through springs and dampers |
| --- | --- | --- |
| Laterally | each axle's share of the mass times its roll centre's height, over its track | the rest, shared between the axles by `roll_stiffness_front_share`, over each track |
| Longitudinally | `anti_pitch_share` of m h a_x / L | the rest |

The springs' stiffness is the one that holds the gradient's angle: in roll
m g (h − h_ra) / gradient, with h_ra the roll axis's height under the centre of gravity. In
steady state the front axle gains m h a_x / L under braking, and the outer wheels gain
m h a_y in all, 55 % of it at the front with the preset.

A wheel that would carry less than nothing lifts off: its load is 0 and its axle's load
rests on the other wheel. The loads always sum to the weight normal to the road (with the
downforce and a trailer's tongue weight).

`ax_sensor` and `ay_sensor` are what accelerometers in the tilted body read:
the specific force − g sin(pitch), and a_y + g sin(roll).

### Road and resistance

- Friction is per wheel, as a multiple of a dry road's.
- On a road at angle θ gravity splits into g sin θ along it and g cos θ normal to it: on a
  30 % grade the tyres carry 4.4 % less than the weight. g is 9.80665 m/s².
- Drag is 0.5 ρ C_dA v |v|, downforce per axle 0.5 ρ C_lA v².
- Rolling resistance is f_r times each tyre's load, at the constant term of the Magic
  Formula's rolling moment (QSY1). A car with its brakes released stands on a grade below
  f_r, 1.2 % with the preset, and rolls down a steeper one.
- There is no vertical road model, so no roughness.

### Standstill

A car comes to rest, and stands, on its tyres' carcasses and its wheels' friction. At rest
a carcass is a spring, and below 1 m/s a damping fades in beside it that critically damps
it with the tyre's share of the car's mass
([Low speed and rest](vehicle_dynamics-tyres.html#low-speed-and-rest)).

After a 0.5 g stop the body springs back a few millimetres, and up to about a centimetre
after a stop on the brakes' full friction, without swinging forwards again. On a slope the
carcasses' deflections carry the pull and the car does not creep: braked hard enough it
moves less than a micrometre in a second, and braked less the wheels slip and it rolls back.
On 15 % that takes the torque of about 15 bar at every caliper of this car.

Without the carcass the lateral and yaw modes would decay at (C_f + C_r) / (m v) and
(l_f² C_f + l_r² C_r) / (I v), without bound as v falls. With it the body sits on four
lateral springs, at about 3.5 Hz.

## Time step

Use sub-steps of at most 100 µs: 10 for a step of a millisecond, 1 for a step of 100 µs.

| Fastest mode | Rate | At 100 µs | Stable below |
| --- | --- | --- | --- |
| A wheel winding up against its carcass | √(C R² / J), about 27 Hz | h ω ≤ 0.017 | 2 |
| At rest, a free wheel's spin against the low-speed damping | k R² / J | h λ ≤ 0.32 | 2 (1 without overshoot) |

These are for loads up to 9.5 kN. The contact slips' lag is integrated exactly, and the
body's modes on its tyres are slower: about 4 Hz, with a damping of about 55 /s. So accuracy
sets the count, not stability. The body's integration is first order, and the
convergence test fails at 7 sub-steps per millisecond.

**At rest steps are skipped.** A step that starts from the same bytes, with the same inputs,
as the last one, which ended where it started, would end there again, so `step()` returns
at once. A stopping car reaches such a fixed point of the floating-point arithmetic in 3 to
4.5 s: 3.3 s on a 1 % grade held by the rolling resistance, 4.2 s on its brakes on 15 %,
4.5 s after a stop from 50 km/h. The skip is exact. A wheel whose brake held it at rest
needs only the torque it was held with, so more brake torque does not end the skipping; a
brake that acted on a turning wheel needs the same torque again.

One threshold belongs to it: with the wheels at rest and roll and pitch within 1e-9 rad (and
rad/s) of their steady values, the body is put on them, since their decay would otherwise
take a minute or more to end in floating point. A settled standstill costs about a tenth of
a moving car; while it settles it costs the same.

## Physics check

`PhysicsCheck` judges any run from the states before and after each step:

| Call | At most 1 when |
| --- | --- |
| `friction_use().car` | the car's acceleration over the ground is within what the tyres' peak friction, the drag, the rolling resistance, the grade and the hitch can give, with a 2.5 % margin |
| `friction_use().tyre` | no tyre passes its friction ellipse by more than the measured tyre does on its own test surface at the same load and speed (2 to 5.3 %) |
| `energy_use().use` | the kinetic energy and the carcasses' elastic energy did not rise by more than the grade and the engine's inertia gave, plus 0.5 J per millisecond |

The energy is not checked (`checked` is false) while the drive torque is positive, with a
trailer, or for a vehicle's first step. The low-friction stops reach 0.991 of the peaks. The
ellipse's allowance comes from a table that fills as it is used; it is never below the
excess at the point itself and at most 0.35 % above it.

## Behaviour worth knowing

- The engaged gear's `gear_ratio` couples the engine's inertia to the rear axle. At 0 only
  the drive torque acts.
- A NaN `drive_torque_nm` (the default) means throttle × `max_drive_torque_nm`.
- `reverse` turns the drive torque round. In either gear the car rolls either way when
  nothing holds it, and reversing with the wheel turned yaws it at v_x tan δ / L.
- Results are the same bits only for the same compiler and flags. Contracted multiply-adds
  (`-march=native`, or GCC's default on AArch64) round differently and give other last
  bits. glibc's `sin` and `cos` can also differ from its `sincos` by one unit in the last
  place, so moving code between functions can change last bits.
- `init()` starts a braked trailer on its drawn-out stop.

## What it was checked against

The tests compute their references themselves, from a separate transcription of the
equations, a closed form, a conservation law or a symmetry.

| Part | Against | Within |
| --- | --- | --- |
| Magic Formula 5.2 | the published equations transcribed apart, 1.5 to 9 kN, −3 to 1.5° camber | 1e-6 of the load |
| Magic Formula 6.1 | values computed independently, dry to glare ice | 1e-3 N |
| Transient tyre | the published relaxation lengths and the analytic lag | 1 % of the step |
| | a tyre released from its peak: dF/dx = C (s − s′(F)) | 4 % of the peak, 2 cm |
| Wheels and differential | their equations of motion; the friction conditions over random axles | 1e-6, 1e-9 |
| Cornering | the linear single-track model at 0.9 and 1.7 m/s² | 6 % |
| | the steady yaw gain v δ / (L + K v²) | 3 % |
| Limits | the lateral limit against the tyres' peaks | 0.85 to 1.01 of µ g |
| | `PhysicsCheck` at every millisecond of stops and spins on µ 0.07 to 0.3, level, ±10 % grade, split | 1 |
| Stops and coasting | closed forms with drag and rolling resistance | 0.2 %, 0.01 % |
| Energy | its change against drive, brakes, resistance and tyre losses | 0.2 % of the turnover |
| Symmetry | mirrored manoeuvres | round-off |
| Time step | the 1 ms course against a quarter step's, over eight manoeuvres | about the model's error at 10 sub-steps |

Not validated against anything independent: the parameters, the roll and pitch dynamics
beyond their steady angles, and the whole car against a real one.

## Known deviations

**Stopping distance.** With an ideal controller holding each wheel at 8 % slip the car stops
from 100 km/h in 35.9 m at 1.10 g (36.2 to 37.1 m at 6 to 15 %). The simulated brake
controller reaches a mean of 1.0 g (2.82 s), about 0.91 of that grip. About 31 m has been
published for the car. That would take 1.27 g, more than the published mean decelerations of 1.05 to
1.15 g that the road friction was fitted to, so the published figures do not agree with each
other. A measured stop of the car would settle it.

**Sine with dwell.** The yaw rate left after the steer depends on values that are only
typical here. With one controller its ratio to the peak, 1 s after the steer, was 0.31 to
0.34 with the centre of gravity at 0.50 m and 0.72 at 0.532 m. At 0.532 m, a front roll
stiffness share of 0.65 or 0.50 gives 0.00 or about 0.4, and a roll gradient of 2.5 or
4.5 °/g gives 0.5 to 0.6 or 0.8. The car sits at the edge of its axles' balance, on the dry
road too.

**Steady bends.** The measured tyre's ply steer and conicity cost each axle about 2.5 % more
slip angle than the linear model asks, both alike. The understeer gradient and the yaw gain
barely move; the sideslip angle moves by about 15 % at 1 m/s².

The tyres' own are on [their page](vehicle_dynamics-tyres.html#known-deviations), the
trailer's on [the driveline's](vehicle_dynamics-driveline.html#limits).

## Missing data

| Data | What it would settle |
| --- | --- |
| The car's roll gradient and front/rear roll stiffness, or its springs, bars and motion ratios | first: they decide the sine with dwell |
| Alignment, roll centres, anti-dive and anti-squat, camber gain, body frequencies or dampers, centre of gravity's height, unsprung mass | the typical values above |
| Tyres measured in the car's own sizes, ideally the original Michelin Pilot Sport, and low-friction curves | [the tyres](vehicle_dynamics-tyres.html#missing-data) |
| Logs of a real car: yaw rate, accelerations, steering and four wheel speeds in a straight stop, a split-friction stop, a slalom or sine with dwell, and a launch on low friction | the whole model |

After new chassis values, look again at the stopping distance and the sine with dwell.

## Tests

`ctest -L vehicle_dynamics`; the targets are `vehicle_dynamics_test_*`.

| Target | Proves |
| --- | --- |
| `tyre`, `tyre_additions`, `tyre_transient`, `tyre_files` | the tyre alone |
| `parameters` | the setters by name, the curves, what is refused |
| `dynamics`, `handling` (`slow`) | Newton's laws, slopes, reverse, load transfer, the differential |
| `references` (`slow`) | closed forms, the single-track model, the energy balance |
| `integration` (`slow`) | the fastest modes, the skipped steps at rest, sub-steps, random inputs |
| `physics_check` (`slow`) | that the check flags what it should |
| `trailer`, `overrun`, `hitch` (`slow`) | sway, tongue weight, the overrun brake |
| `convergence` (`slow`) | the time step's error |
| `road_limits` (`slow`) | the friction and energy limits on low friction |

Run `convergence` after any change to the stepping. It compares against a quarter step at
every millisecond of a step steer, a cycling stop in a bend, a split-friction launch, a 5 s
locked slide down a 25 % slope, a split-friction stop from 120 km/h that spins the car, a
stop on ice, a stop from 30 km/h to rest, and a crawl at full lock braked to rest from
7 km/h.
