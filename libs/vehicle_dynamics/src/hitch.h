// The trailer and its hitch over one sub-step. Internal to the library.
#pragma once

#include "vehicle_dynamics/parameters.h"
#include "vehicle_dynamics/state.h"

namespace vehicle_dynamics::internal {

// The car's accelerations without the hitch, and the road.
struct HitchInputs {
    double car_ax;
    double car_ay;
    double car_yaw_accel;
    double friction;  // at the trailer's axle
    double cos_slope;
    double slope_accel;
    double h;
};

struct HitchSolution {
    double lateral_n = 0;  // on the trailer, along its lateral axis and along the drawbar
    double longitudinal_n = 0;
    double trailer_yaw_accel = 0;
    double axle_slip_angle_rad = 0;
    double axle_longitudinal_n = 0;  // the brakes and the rolling resistance on the trailer, + forwards
    double trailer_accel = 0;        // along its axis
    double stroke_m = 0;             // the overrun device's stroke and its rate at the sub-step's end
    double stroke_rate = 0;
    double car_x_n = 0;  // the hitch's force on the car along its axes, and its yaw moment
    double car_y_n = 0;
    double car_yaw_nm = 0;
};

HitchSolution solve_hitch(const VehicleParams& P, const BodyState& car, const TrailerState& trailer,
                          const HitchInputs& in);

// Moves the trailer over the sub-step. `car_yaw_accel` is the car's with the hitch's moment in it.
void apply_hitch(const VehicleParams& P, TrailerState& trailer, const HitchSolution& hitch, const HitchInputs& in,
                 double car_yaw_accel);

}  // namespace vehicle_dynamics::internal
