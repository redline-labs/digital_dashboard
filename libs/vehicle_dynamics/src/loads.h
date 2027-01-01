// The tyres' loads, and the body's roll and pitch that move them. Internal to the library.
#pragma once

#include "vehicle_dynamics/parameters.h"
#include "vehicle_dynamics/state.h"
#include "vehicle_dynamics/wheels.h"

namespace vehicle_dynamics::internal {

// A natural frequency in rad/s, at least 0.1 Hz's: a body that never settles is no body.
double angular_frequency(double frequency_hz);

// The steady roll and pitch at a lateral acceleration and a specific force along the road: the gradients'.
double steady_roll_rad(const VehicleParams& P, double ay);
double steady_pitch_rad(const VehicleParams& P, double specific_force_x);

// The specific force along the car's axis as its pitch feels it: a trailer's force acts at the hitch's height, not at
// the centre of gravity's.
double pitching_specific_force_x(const VehicleParams& P, const BodyState& body, const TrailerState& trailer);

PerWheel<double> wheel_loads(const VehicleParams& P, const BodyState& body, const TrailerState& trailer,
                             double cos_slope);

}  // namespace vehicle_dynamics::internal
