// Cars by name.
#pragma once

#include "vehicle_dynamics/parameters.h"

namespace vehicle_dynamics {

// A BMW E92 M3 coupe with its six-speed manual gearbox, on the "conti-sc5-19" tyres. No trailer, but its tow hitch.
// docs/libs/vehicle_dynamics.md says which values are the car's, which are typical and which were fitted.
VehicleParams e92_m3();

}  // namespace vehicle_dynamics
