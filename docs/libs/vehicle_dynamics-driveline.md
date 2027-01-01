---
title: vehicle_dynamics driveline and trailer
parent: Libraries
---

# vehicle_dynamics driveline and trailer

## Overview

The rear differential and the trailer are part of `Vehicle`. The engine and gearbox are
numbers only (`EngineParams`): the caller chooses the gear, works out the torque at the rear
axle, and passes both in `VehicleInputs`. Of the engine, `Vehicle` itself uses the inertia
and the idle speed.

## Engine and gearbox

The [E92 M3 preset](vehicle_dynamics.html#the-e92-m3-preset) has the car's S65 V8 and its
six-speed gearbox.

| Value | Key | Preset |
| --- | --- | --- |
| Full-load torque, up to 12 points | `full_load` | 250 N m at 1000 rpm, 310 at 2000, 350 at 3000, 400 at 3900, 385 at 5000, 370 at 6000 and 7000, 355 at 8300 (about 309 kW) |
| Gear ratios | `gear_ratios` | 4.055, 2.396, 1.582, 1.192, 1.000, 0.872 |
| Final drive | `final_drive_ratio` | 3.846 (overall 15.6, 9.2, 6.1, 4.6, 3.8, 3.4) |
| Idle | `idle_rpm` | 750 rpm |
| Rev limiter | `rev_limit_rpm`, `rev_limit_range_rpm` | from 8300 rpm to no torque 200 rpm higher |
| Shift speeds | `upshift_rpm`, `downshift_rpm` | 4500, 2500 rpm |
| Overrun drag | `overrun_torque_nm`, `overrun_redline_torque_nm`, `overrun_min_rpm` | −30 N m up to 1000 rpm, rising to −70 N m at the rev limit |
| Inertia of crank, flywheel and clutch | `engine_inertia_kgm2` | 0.18 kg m² |
| Dead time of a torque request | `torque_delay_s` | 0.02 s |
| Lag of the air path | `air_path_lag_s` | 0.15 s, first order |

The full-load curve is a rounded reading of published figures, linear between its points and
held beyond them. The other engine values are typical, not measured.

`full_load_nm()` and `overrun_nm()` give the curves. `driver_wish_nm()` gives the torque a
pedal asks for: pedal × full load × rev limiter. Above 1000 rpm a pedal under 5 % blends
linearly into the overrun's drag, so that small pedal steps make no torque step.

`Vehicle` does not read the shift speeds, the dead time and the lag. They are for a driving
model built on the library.

## Differential

An open differential with a lock that senses the speed difference: 20 N m per rad/s, at most
1500 N m (`lsd_locking_nm_per_rad_s`, `lsd_max_nm`). It moves torque from the faster rear
wheel to the slower one. The lock's torque is taken at the sub-step's end,
T = k Δω_free / (1 + 2 k h / J), so any rate is stable: 0 is an open differential, and a very
large one a locked differential, up to the limit.

The clutch is in when the rear axle's mean speed times `gear_ratio` is above the idle speed.
Then:

- The engine's inertia, times the ratio squared, slows every change of the rear wheels' mean
  speed. In first gear that is about 22 kg m² against each wheel's 1.2, so a wheel on ice
  spins up much more slowly.
- The wheels' difference sees only their own inertia. Braking one rear wheel drives the
  other, which is how brake-based traction control helps the wheel that grips.

Below the idle speed the clutch slips: the torque passes, the inertia does not.

A negative drive torque is the overrun's drag. It acts against the way the driven axle
turns, also when a car that has spun rolls backwards in a forward gear.

The brakes and the lock are solved together as friction at the sub-step's end
(`rear_axle.h`). A brake gives its full torque against the way its wheel turns, and a brake
that holds its wheel gives only what holds it, so only that much reaches the other wheel.
The step is the minimum of a strictly convex function (Moreau's time-stepping), so it has
exactly one solution, found by trying the modes: each wheel turning either way or held, the
lock within its limit or at either one.

There is no torsional compliance in the driveline.

## Trailer

A single-axle trailer on the tow hitch, enough to sway by itself and to push on the car in a
stop through its overrun brake. Without one (`trailer_mass_kg` 0) none of it runs.

### Model

It adds two degrees of freedom: the articulation θ about the hitch, positive with the
drawbar turned to the left and the tail out to the right, and the overrun device's stroke s,
0 with the drawbar drawn out to its stop. Below, d is the hitch's distance behind the car's
centre of gravity, z_h its height, a and b the distances from the hitch to the trailer's
centre of gravity and axle, h_t the height of that centre, and m the trailer's mass.

**Side force.** The axle's force is linear in its slip angle and saturates smoothly (tanh)
at the grip its brakes leave it, √(G² − B²), with G the friction times the axle's load. The
friction is the mean of the car's rear wheels'.

**Braking force.** Rolling, the axle resists with its rolling resistance and, forwards, its
brakes. Below 0.05 m/s it holds the trailer while the force needed is within what these can
give (Karnopp's stick-slip), since this axle has no tyre carcass to stand on. Backwards the
brakes are released, as an overrun brake's automatic reverse does; UN R13 Annex 12 3.4
allows it a drag of up to 0.08 of the weight.

**Overrun device.** The drawbar slides against a damper. It stays drawn out until the push
passes the threshold K_A, then takes up the brake shoes' clearance at that push, and then
the push rises linearly to D* at the end of the stroke. The brakes give
B = i (push − K_A), at most the axle's grip. Unbraked (`trailer_braked` 0, allowed in the EU
up to 750 kg) the drawbar is rigid.

**End stops.** At either end of the stroke is a buffer, a spring k_e with an elastomer's
damping c_e = η √(k_e m_r), with m_r the reduced mass of car and trailer. Drawn out, the
return spring presses the drawbar on its stop with K_A; cruising with the caravan below
compresses it by 0.11 mm. Meeting a stop is then a short damped contact at about 13 Hz.
Taken in one 50 µs step, a closing speed of 0.07 m/s would load the hitch with about 280 kN;
the buffer takes it with 3.3 kN at most.

**Hitch.** The hitch's lateral force F and longitudinal force P come from two linear
equations per sub-step: the trailer's lateral, yaw and longitudinal equations with the
overrun device's law and the axle's mode. The device is taken at the sub-step's end, so it
is stable at any stiffness. The car gets the opposite forces and the yaw moment
d (F cos θ + P sin θ).

**Tongue weight.** m g (b − a) / b rests on the hitch, changed by
(z_h P − h_t m (a_t + g sin θ_slope cos θ)) / b, so braking adds to it. It loads the car's
rear axle with its lever and takes load off the front axle. The change is at most the
trailer axle's static share: a trailer pitching onto its nose is not modelled. The car's
wheel loads never fall below 0.

**Pitch.** The car's load transfer takes the hitch's force at the hitch's height: in steady
state the front axle gains (−m_car h a_x + H z_h) / L, with H the hitch's force on the car.

### Behaviour

The damping of the sway falls with the speed, so above a critical speed a sway grows by
itself. That speed falls with less weight on the hitch and with more yaw inertia, and rises
with stiffer trailer tyres. A caravan with 3.5 to 4.2 m to its axle sways at about 0.6 Hz.

The caravan of the tests has 1400 kg, 3200 kg m², 3.5 m from hitch to axle, 1 % of its weight
on the hitch and 80 kN/rad. Behind the M3 its sway dies out below about 108 km/h and grows
by about a fifth per half-wave at 115 km/h.

A braked trailer pushes on the car with about 1 / (1 + i) of what its deceleration needs
beyond the threshold, an unbraked one with all of it. From 100 km/h, with 720 N m at each
front brake and 400 N m at each rear one:

| | Stopping distance |
| --- | --- |
| The car alone | 97 m |
| With the caravan, braked | 111 m |
| With the caravan, unbraked | 170 m |

### Parameters

Forces marked with g are shares of the trailer's weight, as R13 states them, so they fit any
mass.

| Key | Default | From |
| --- | --- | --- |
| `trailer_mass_kg` | 0, no trailer | |
| `trailer_yaw_inertia_kgm2` | 0, must be above 0 with a trailer | |
| `trailer_hitch_to_cg_m`, `trailer_hitch_to_axle_m` | 0; 0 ≤ a ≤ b, b above 0 | |
| `trailer_cornering_stiffness_n_per_rad` | 0, must be above 0; both tyres together | |
| `trailer_cg_height_m` | 1.0 m | chosen, plausible for a caravan |
| `trailer_rolling_resistance` | 0.01 | R13 Annex 12 9.3.1 reckons with 0.01 |
| `trailer_braked` | 1 | |
| `trailer_overrun_threshold` (K_A) | 0.03 g | R13 Annex 12 4.3 and 9.2.3.1: 0.02 to 0.04; Knott: 975 N, 2.8 to 3.6 % |
| `trailer_overrun_full_push` (D*) | 0.10 g | R13 Annex 12 9.3.1: the push for the required braking of 0.50 g, with a rigid drawbar |
| `trailer_overrun_ratio` (i) | 8 | R13 needs 0.49 / (0.10 − 0.03) = 7.0; Knott: 0.9 × 3.23 × 1.076 m / 0.36 m = 8.7 at its largest tyre. 8 gives 0.56 g at the stroke's end |
| `trailer_overrun_stroke_m` | 0.09 m | Knott |
| `trailer_overrun_free_stroke_m` | 0.03 m | chosen, a third of the stroke; Knott's reversing travel is 30 mm |
| `trailer_overrun_push_in` | 0.07 g for a stroke per second | R13 Annex 12 4.4 and 9.2.3.2: at most 0.10; Knott: 2200 N, 6.3 to 8.2 % |
| `trailer_overrun_pull_out` | 0.20 g for a stroke per second | R13 Annex 12 4.5 and 9.2.3.3: 0.1 to 0.5; Knott: 5800 N, 16.6 to 21.5 % |
| `trailer_overrun_stop_n_per_m` (k_e) | 5 kN/mm | chosen: a steel stop with an elastomer ring and the tow bar's bending |
| `trailer_overrun_stop_loss_factor` (η) | 0.2 | chosen: filled rubber has 0.1 to 0.3 |

`unusable()` also refuses a free stroke that is not below the stroke, a threshold that is
not below the full push, a negative ratio, a push-in not above the threshold, a pull-out or
buffer stiffness not above 0, and a negative loss factor.

No stiffness or damping of an overrun device's end stops was found published. The result
does not hang on it: at 0.07 m/s the contact's peak force is 2.4, 3.3 and 6.5 kN for 2, 5 and
20 kN/mm. With the device's own damper the drawn-out stop's contact has ζ about 0.4 and the
pushed-in one's about 0.15. The stroke's own mode is at about 0.7 Hz, near critical damping.

Sources: UN R13 Annex 12, with the same text in
[Directive 71/320/EEC Annex VIII](https://legislation.gov.uk/eudr/1971/320/annex/VIII/2013-07-01)
and Regulation (EU) 2016/194; Knott GmbH, "Zuordnung der Auflaufeinrichtung, der
Übertragungseinrichtung und der Bremsen am Anhänger", KFG35-D with wheel brakes 25-2025,
13 May 2002. That device is for two-axle trailers of 2.7 to 3.5 t. No data was found for a
single-axle one of 1.4 t.

### Limits

- One rigid axle; no roll, no suspension, no air drag on the trailer.
- The linkage has no mass and the brakes no fade or hysteresis, so their force follows the
  stroke at once.
- Backwards the brakes are released entirely.
- No compliance or play in the hitch besides the stroke.
- The parameters are a plausible caravan, not a measured one.
