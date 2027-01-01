// The wheels' rotation over one sub-step. Internal to the library.
#pragma once

#include "vehicle_dynamics/parameters.h"
#include "vehicle_dynamics/state.h"
#include "vehicle_dynamics/wheels.h"

namespace vehicle_dynamics::internal {

// In while the engine turns above its idle speed at the rear axle's mean speed; below that it slips.
bool clutch_in(const VehicleParams& P, const PerWheel<double>& omega_rad_s, double gear_ratio);

// The torques on the wheels (N m).
struct WheelTorques {
    PerWheel<double> road;     // the tyre's force on the wheel, about its axle
    PerWheel<double> rolling;  // the rolling resistance's moment, a friction against the wheel's turn
    PerWheel<double> brake;    // what each brake can give, a friction too
    double axle_drive = 0;     // on the differential's carrier
};

// How the brakes' torques entered a step: through a brake that acted on a turning wheel (then only the same torques
// give the same step), or else only through the wheels their friction held at rest, each of which needs at least a
// torque.
struct BrakesInStep {
    bool exactly = false;
    PerWheel<double> least_nm;
};

// Steps `omega_rad_s` by h seconds and records the brakes' part in `brakes`.
DrivelineState spin_wheels(const VehicleParams& P, PerWheel<double>& omega_rad_s, double h, const WheelTorques& torques,
                           double gear_ratio, BrakesInStep& brakes);

}  // namespace vehicle_dynamics::internal
