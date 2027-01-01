---
title: vehicle_dynamics tyres
parent: Libraries
---

# vehicle_dynamics tyres

## Overview

Each of the car's tyres is Pacejka's Magic Formula for the steady forces, and his single
contact point model for how the forces build up. The formula is MF-Tyre 6.1/6.2, and
MF 5.2 (PAC2002) as well. A coefficient set comes from a tyre property file (`.tir`): one
measured tyre is built in, with two sizes derived from it, and a file can be read at run
time.

Not modelled: the aligning torque, the overturning moment, turn slip, and anything
vertical. The rolling resistance is a parameter of the
[vehicle](vehicle_dynamics.html#road-and-resistance), not of the tyre.

The book cited below is Pacejka, *Tire and Vehicle Dynamics*, 3rd edition, unless the 2nd
is named.

## Using a tyre

```cpp
using namespace vehicle_dynamics;
VehicleParams car = e92_m3();

car.set_tyres(*find_tyre_set("conti-sc5-19"));         // a built-in set

TyreFile file = read_tir("/path/to/my_265_30R19.tir"); // throws "FILE:LINE: what"
car.tyre_rear = file.coefficients;
car.tyre_road_friction = 0.85;
```

`magic_formula()` gives the forces of one tyre at one pair of slips, and `write_tir()` a
property file of any coefficient set. Written numbers read back as the same doubles.

## The built-in tyres

| Name | Tyre |
| --- | --- |
| `conti-sc5-255-35r19` | Continental SportContact 5 SSR 255/35 R19 92Y (run-flat), measured: MF 5.2 (`FITTYP` 6), 2.4 bar, dry sandpaper, 40 km/h, combined slip, with Continental's speed gradients |
| `conti-sc5-245-35r19` | the same in 245/35 R19, the M3's 19-inch front size, derived |
| `conti-sc5-265-30r19` | the same in 265/30 R19, the M3's rear size, derived |

The measured file is `libs/vehicle_dynamics/src/data/continental_sportcontact5_255_35R19.tir`,
with its own header. It is embedded and read while the library compiles, by the same reader
that reads files at run time. A malformed built-in file fails the build with the reader's
message.

A set is a car's tyres with how they fit it. There is one:

| Set | Front, rear | Road friction | Road sliding | Stiffness scale front, rear |
| --- | --- | --- | --- | --- |
| `conti-sc5-19` | the two derived sizes | 0.80 | 0.65 | 0.8241, 1.3015 |

On the dry road at the car's static loads and 40 km/h they grip with µ 1.10 braking, peaking
at about 10 % slip and keeping 0.55 of the peak locked, and µ 0.99 cornering, peaking near
7°.

### The derived sizes

A size of the same line keeps every coefficient but two:

- The unloaded radius goes with the nominal size's. The measured tyre is 0.7 % under its
  nominal 0.3306 m, which gives 0.3248 m front and 0.3186 m rear. It sets the relaxation
  lengths; the rolling radius is the vehicle's `tyre_radius_m`.
- The cornering stiffness (`LKY`) goes with the section width at the same load and pressure:
  0.961 front, 1.039 rear. This is a first-order effect that matters little, since each
  axle's stiffness is fitted afterwards. A lower sidewall stiffens a tyre too, by an amount
  that no data here gives, so the aspect ratio is not used.

Kept as measured are the slip stiffness (a wider tyre's contact patch is wider and shorter,
and the two effects roughly cancel) and the friction with its load sensitivity (the sizes'
load ratings differ by a few percent, which would move µ by less than 1 %).

## Fitting a tyre to the car

**`tyre_road_friction`** is a dry road's friction (µ 1 in the inputs) as a multiple of the
dataset's. Flat-track machines measure on sandpaper, which grips more than a road: 0.75 to
0.85 suits such data, and 1 a dataset from a road surface. The Continental grips on
sandpaper with µ 1.34 braking and 1.18 cornering at its nominal load of 6500 N, and more at
the M3's 4.2 kN. The factor 0.80 puts it where the car's published stops (1.05 to 1.15 g
mean from 100 km/h) and skidpad (0.95 g) ask for.

**`tyre_road_sliding`** is the road's sliding friction as a fraction of the peak, a floor
under the force past it. On sandpaper the Continental falls to 0.52 of its braking peak
when locked. Asphalt holds more:

| Source | Locked, as a fraction of the peak |
| --- | --- |
| Burckhardt's dry asphalt, wet asphalt | 0.65, 0.64 |
| Skid trailer at 64 km/h, 16 car tyre models, two of each, asphalt (NHTSA, DOT HS 811 154) | 0.53 to 0.83, mean 0.68; performance summer tyres 0.53 to 0.55 |
| The same on concrete | 0.63 to 0.92, mean 0.77; performance 0.63 to 0.69 |
| Wong, *Theory of Ground Vehicles*, 2nd ed., Table 1.2, dry roads, no tyre or speed named | 0.75 against a peak of 0.8 to 0.9 |

With the sandpaper's fall-off a controller made for roads holds the front wheels locked for
250 ms in dry stops. A truck tyre on asphalt keeps about 1.2 times as much at 16 km/h of
sliding as at 64 km/h (Wong, Fig. 1.20), but the floor here does not change with the sliding
speed. What it should be at the end of a stop is an open question.

**`cornering_stiffness_scale_front`** and **`_rear`** are each axle's stiffness as a
multiple of its tyres'. They hold what the suspension adds: the front's compliance steer
softens its axle, and the rear's toe under side force stiffens it. They were fitted at
100 km/h so that the axles have the [stiffnesses of the brake controller's
model](vehicle_dynamics.html#the-e92-m3-preset). With the speed gradients both axles soften
by about 2.5 % per 40 km/h, which moves the yaw gain by less than 2 % over 60 to 140 km/h.
A scale far from 1 is worth a note.

**`camber_front_deg`**, **`camber_rear_deg`** are the static camber, negative with the tops
leaning in. **`tyre_relaxation_scale`** multiplies the relaxation lengths. A small one makes
the force follow the slip almost at once; it must be above 0, as nothing would hold the car
at rest without a carcass.

## The steady forces

The pure-slip curves are D sin(C atan(B x − E (B x − atan B x))), in the longitudinal slip κ
and the slip angle α, with the effects of load, camber and, for MF 6.1, inflation pressure.
Under combined slip each is weighted by the other direction's slip. Braked to a lock the
side force all but vanishes, so a locked front axle does not steer the car.

The axes are ISO's. Camber is positive with the wheel's top leaning to its right. A tyre on
the side of the car it was not measured as is mirrored, so its conicity and ply steer cancel
across the car as a real tyre's do.

### MF 5.2 sets

They run through the same code with 5.2's own terms: no pressure, the camber angle instead
of its sine, PHY3's camber shift instead of PKY6 and PKY7, and PKY4 fixed at 2. Two choices
are shared with MF 6.1 on purpose:

- The slip angle enters as tan α, as in Pacejka's 2nd edition. MSC's PAC2002 takes α. They
  differ by 0.3 % at 5° and 1 % at 10°, and the coefficients do not say which the fit used.
- The stiffnesses fall with the friction by the degressive factor below. At friction 1 that
  is the published formula; at the dry road's 0.80 the stiffnesses are 2.4 % lower, and the
  axle scales were fitted with it.

### Low friction

Friction scales the peaks, while the slip and cornering stiffnesses fall only by
10 µ / (1 + 9 µ). So on low friction the curve peaks at a smaller slip. On glare ice
(µ 0.07) the factor is 0.37 where the friction's own is 0.056.

For comparison, Burckhardt's measured curves peak at 17 % slip on dry asphalt, 13 % on wet
(µ 0.8) and 6 % on snow (µ 0.19, 0.68 left when locked), and are flat from about 2 % on ice
(µ 0.05). Measured low-friction curves disagree among themselves. The shape here on wet,
snow and ice is the formula's, and has not been validated.

## What is added to the published formula

At the dataset's own friction, upright, before the peak and within the measured slips, the
forces are the published ones. Beyond that:

**Slip limits.** The formula takes its slips within the file's `KPUMIN..KPUMAX` and
`ALPMIN..ALPMAX` (±1.5 and ±90° for the Continental), as MF-Tyre does. Past them a fitted
term has no data behind it. The Continental's κ-induced side force is linear in κ
(RVY1 −1280, RVY6 −3e-7), so it would grow without bound for a wheel spinning at walking
pace; at κ 1.5 it is about 1 % of µ F_z. That term takes the raw κ, not the scaled one
below, because its amplitude already carries the friction.

**Weights at least 0.** A fitted shape factor above 1 (the Continental's `RCY1` 1.12) turns
the side force's weight negative past about 45 % braking slip, and a locked wheel would push
sideways the wrong way with 8 to 12 % of its free side force. Floored, a locked wheel keeps
about 30 N, the κ-induced part.

**Combined slip on any road.** MF 6.1 scales the friction into the peaks but leaves the
weights functions of the raw slips, which barely act at the small slips of low friction. The
Continental would pass its friction ellipse by 4 % on a dry road, 17 % wet, 26 % on snow and
37 % on glare ice. Here the weights take the slips times
s = (1 + 9 λ₁) / (1 + 9 λ), with λ the road's friction scale and λ₁ the test surface's: the
similarity method's normalised slip (section 4.2) relative to the test surface. s is 1 at
the dataset's own friction and about 6.6 on glare ice. No road then passes the ellipse by
more than the measured tyre does on its own surface (4.7 %, braking at 8 % slip and −5°),
without a clamp.

**Zero-slip forces saturate.** Conicity, ply steer and the camber's vertical shift come from
the tread's deflection, so they cannot pass µ F_z. As published they are added outside the
sine with the degressive factor, whose ratio to the peak grows to about 8 on glare ice; the
force would pass the measured ellipse by up to 0.55 % upright there, and at −2° of camber by
0.8 % on a dry road and 30 % on glare ice. Here S_V / s stays outside the sine and the rest
moves into the curve as a horizontal shift of S_V (1 − 1/s) / (B C D). At small slip the
forces are MF 6.1's to first order, on any road.

**Sliding floor.** Past its peak each curve falls no lower than the sliding friction: the
dataset's locked-wheel force (the braking curve at κ −1), or `tyre_road_sliding` if higher.
Sliding has no direction, so the same force floors the side force. Without it a shape factor
well above 1 (`PCY1` 2.23) takes the side force towards zero past the measured range: on a
wet road to a third of its peak at 20°. With a road sliding fraction given, the braking
curve's floor falls linearly from the peak to that fraction at a lock, as Burckhardt's
asphalt curves do (dry: 0.96 of the peak at 30 % slip, where the sandpaper's curve is down
to 0.69).

**The axle's compliance.** The cornering stiffness scale is a compliance in series with the
tyre: the tyre runs at α + (1/scale − 1) F_y / |K_y|, so at small angles the axle is `scale`
times as stiff and the tyre keeps its own peak and fall. Scaling the curve itself would make
the rear peak at 5.7°, and the car would spin out of a sine with dwell that it survives with
the compliance. Two iterations leave the side force within 0.07 % of the load. Each iterate
is folded back at ±90°, as an angle pushed past it would turn the side force along the slide.

**Speed gradients.** Continental gives how the friction and the stiffnesses change with the
speed away from `LONGVL`: per 100 km/h above 40 km/h µ falls by 1.9 % and the stiffnesses by
6.2 %. The degressive factor does not take the friction's gradient, as the stiffnesses have
their own.

Left as measured: the side force rolling straight (290 N at the nominal load, about 190 N at
4.2 kN), which cancels across the car like 0.1° of toe.

## How the forces build up

The contact patch hangs from the rim on the carcass's longitudinal and lateral springs. The
formula gives the force at the patch's own slips s′, and the carcass carries it, F = C u.
With V_s the wheel's slip velocity and V its rolling speed, per direction:

dF/dt = C (V_s − |V| s′), ds′/dt = (V_s − |V| s′) / σ(s′), σ(s′) = (∂F/∂s′) / C

This is the fully non-linear form of chapter 7, as written by Romano, Bruzelius, Hjort and
Jacobson in *Vehicle System Dynamics* 61 (2023), equations 7 to 17. Higuchi and Pacejka
(1997) measured the lengths falling as a tyre slides.

### Lengths and stiffnesses

At zero slip σ is the file's own length (`PTX1..3`, `PTY1..2`), which fixes the carcass's
stiffness, C = K₀ / σ₀, with K₀ the slip or cornering stiffness where the length was
measured. For the Continental:

| | Longitudinal | Lateral |
| --- | --- | --- |
| σ₀ at the front's static load | 0.40 m | 0.53 m |
| σ₀ at the nominal load | 0.62 m | |
| C at the static loads, with the axles' compliance | about 320 kN/m | 160 kN/m front, 280 kN/m rear |

The carcass is the same on any road; the lengths fall with the stiffnesses. A file without
`PTX*` or `PTY*` gets a length of 5 cm in that direction.

The wheel's wind-up against the carcass is about 27 Hz, damped only by the rolling: ζ about
V / (2 σ · 170 rad/s), 0.15 at 20 m/s and 0.02 at 3 m/s.

### Past the peak

The slope is 0 or negative there, and the patch slides. The length is floored at 5 cm,
short against σ₀ and the patch's half length (about 9 cm) but long enough for the contact
slip to cross the peak in resolved steps; 2 cm fails the time-step test. Braked at its peak
and released to 1 % slip, the tyre regains half its force within 0.19 m.

A patch sliding more than 45° sideways follows its slip over the distance it slides, not
only the one it rolls. Otherwise its force would lag a slide's turning and push a car
spinning on locked wheels on, by 2.6 J a step.

When the slip velocity turns more than 90° against the sliding, the patch sticks again. Both
contact slips restart on the rising part of the curve, at the slips whose force is the one
the carcass carried in the last sub-step, so force, deflection and elastic energy go on
unbroken. The other ways tried each make energy or force from nothing:

| Restart | What goes wrong |
| --- | --- |
| cross the falling branch over the floor's length | a brake released at walking pace drives the wheels on for 15 ms, up to 29 J a step |
| at the peak | a car braked to rest on locked wheels gains up to 1 J a step |
| the longitudinal slip alone | the side force jumps from 95 to 625 N in a sub-step |
| at the slips scaled down in their direction | a side force of 1.2 kN from nothing, 0.54 J |
| at the sliding force of the present load | a car rocking at rest winds its carcasses up, 0.52 J in 100 µs |

### When load or friction changes

The deflection is the state, so the carcass keeps its force when load, friction, speed or
camber change between sub-steps. The contact slips move by the ratio of the zero-slip
lengths at the two loads, then to the slips that give the carried force under the new
conditions. Near the peak the force at fixed slips is µ F_z, so without this a rising load
would raise the force at no slip, up to 1.1 J in a millisecond for a car rocking at rest.

If the peak has fallen below the carried force, the patch slides at the lower force. A
sliding patch's force rises by at most C |V_s| h over a sub-step, which is what its slide
winds into the carcass (97 N at 5 m/s over 100 µs). The force is held instead of C u, as C
moves by about 3·10⁻⁵ of itself over 100 µs of load transfer, less than 2 mJ on the largest
carcass. Romano and others (section 5.2) apply the same rule to measured braking.

### Stepping

The contact slips move by their equation, exactly for a length held over the sub-step. A
gripping patch then steps its carcass's force instead, by C (V_s − |V| s′) h per direction,
to the slips that give that force, both components together. That takes in the cross lengths
(∂F_x/∂α, ∂F_y/∂κ), which the slip step alone leaves out: near the peak the slip step moved
the force by less than the spring does, and a car braked to rest on ice gained up to 0.93 J
in a millisecond. A force that no slips give leaves the slip step, and the patch slides.

The method is first order. Near the peak it moves the slips fastest: the path of the step
steer in the time-step test leaves its quarter step's by 0.86 mm (0.60 mm when stepping the
slips).

### Low speed and rest

At |V| = 0 the carcass is a spring that takes the slip velocity. Below `VXLOW` (1 m/s) a
damper k V_s fades in beside it by ½ (1 + cos(π V / VXLOW)), as in MF-Tyre (Pacejka and
Besselink, 1997). It acts through the formula's slips, so it saturates with the tyre, and
only while it takes energy; on the falling branch it would push a sliding patch on, by 3 J a
step. The force is the damped one or the carcass's, whole, since a mix would pass the
friction ellipse by up to 28 %.

Property files give no damping for this (MF-Swift's `DAMP_VLOW` is not in the
Continental's). The model takes what critically damps the carcass with the tyre's share of
the car's mass, k = 2 √(C F_z / g): at 4.2 kN about 23 kN s/m longitudinally and 16 and
22 kN s/m laterally, front and rear.

## The property file

The MF-Tyre / Adams format: `[SECTION]`s of `KEY = value` lines, `$` a comment to the end of
the line, `!` a comment line.

| Read | |
| --- | --- |
| `FITTYP` | 61 or 62 (MF 6.1, 6.2), or 5, 6, 52 (MF 5.2). Any other is refused. |
| `TYRESIDE` | the side the tyre was measured as |
| `KPUMIN`, `KPUMAX`, `ALPMIN`, `ALPMAX` | the slip limits; without them there are none |
| `[UNITS]` | length, force, time, pressure and mass, converted to SI. A pressure unit left out is the force over the length squared. An angle unit other than radians is refused. |
| Coefficients | by name. Required are `PCX1 PDX1 PDX2 PEX1 PKX1 RBX1 RBX2 RCX1`, `PCY1 PDY1 PDY2 PEY1 PKY1 PKY2 RBY1 RBY2 RCY1`, `FNOMIN` and `UNLOADED_RADIUS`. Any other left out keeps the value that switches it off, and `absent_coefficients()` lists them. |
| `LMUXSpeedGrad`, `LMUYSpeedGrad`, `LKXSpeedGrad`, `LKYSpeedGrad` | Continental's, from lines like `! : COMMENT :  LKXSpeedGrad  (1/m/s)  -0.00224457`, or as a key. Per m/s from `LONGVL`; another unit is refused. |
| `WIDTH`, `ASPECT_RATIO`, `RIM_RADIUS` | the nominal size a derived size is scaled from |

Everything else is skipped: the aligning torque's `Q*`, the vertical stiffness, the
`[SHAPE]` tables. An MF 5.2 file's pressure terms are ignored. Errors name the file and the
line. Numbers of up to 15 significant digits are read exactly as `strtod` reads them.

### Adding a tyre

1. Put the file in `libs/vehicle_dynamics/src/data/`, with its source in its header.
2. In `src/tyre_catalogue.cpp` embed it, assert that it reads, and list it. Derive other
   sizes with `resized`.
3. For a set, give the road friction its test surface asks for and the stiffness scales that
   the test `tyre_set_fits_the_yaw_reference` asks for.
4. Before making it a preset's set, run all tests, the slow ones too.

## Known deviations

- Cambered by −2° the tyre passes its test surface's ellipse excess by 0.03 % on a dry road,
  0.4 % on ice (µ 0.1) and 1.6 % (front) to 2.9 % (rear) on glare ice. The camber's
  horizontal shift has no friction factor in MF 6.1. The preset's tyres are upright.
- The low-speed damping is chosen, not measured.
- Each direction's contact slip lags over its own length while the patch slides, so a wheel
  released from a lock regains its side force as its longitudinal slip recovers.
- The rubber's own damping (MF-Swift's `DAMP_RESIDUAL`) is missing, and the carcass's
  stiffnesses are inferred from the lengths, not measured.
- On glare ice each rear tyre rolling straight pushes about 70 N sideways, 24 % of its
  lateral peak. At 4.1 kN the side force rolling straight is 3.7 % of the peak on the test
  surface; conicity's part is 0.27 % there and 1.8 % on glare ice. The two sides cancel.
- On wet roads the balance hangs on the front curve past its peak. At µ 0.5 and 8° it has
  0.79 of its peak; 1 % less (`LEY` 0.92 to 0.90) took the median sideslip of one controlled
  slalom from 8° to 3°. Without wet data no setting is the right one.

## Missing data

| Data | What it would settle |
| --- | --- |
| `.tir` files in the car's own sizes (245/35 and 265/30 R19, or the 18-inch 245/40 and 265/40), ideally the original Michelin Pilot Sport, MF 6.1 or 6.2 with pressure terms | front and rear tyres that differ as measured |
| Slip curves of one tyre on wet, snow and ice | the degressive factor, the sliding fraction, and whether one friction scale is enough |
| `LONGITUDINAL_STIFFNESS`, `LATERAL_STIFFNESS`, `DAMP_RESIDUAL`, `DAMP_VLOW`, or a car's stop and settle | the carcass |
| Wheel speeds of a real launch and stop | the wind-up's damping |
