// The wheels, the tyres' forces and the body over one step. Internal to the library.
#pragma once

#include "spin.h"
#include "vehicle_dynamics/parameters.h"
#include "vehicle_dynamics/state.h"

namespace vehicle_dynamics::internal {

// Steps `state` by dt seconds in `substeps` sub-steps; says how the brakes entered it.
BrakesInStep step_wheels_and_body(const VehicleParams& P, VehicleState& state, double dt, const VehicleInputs& in,
                                  int substeps);

// The torque the inputs drive the rear axle with, before the gear's direction.
double axle_drive_torque_nm(const VehicleParams& P, const VehicleInputs& in);

// The conditions a wheel's tyre runs at, but for its load, camber and speed.
TyreConditions road_conditions(const VehicleParams& P, Wheel wheel, double mu);

inline const TyreCoefficients& tyre_of(const VehicleParams& P, Wheel wheel) {
    return is_rear(wheel) ? P.tyre_rear : P.tyre_front;
}

}  // namespace vehicle_dynamics::internal
