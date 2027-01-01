// A car towing a caravan.
#pragma once

#include <cmath>

#include "rig.h"
#include "vehicle_dynamics/presets.h"

namespace vehicle_dynamics::test {

// A nose-light caravan: 1400 kg, 3200 kg m^2, its axle 3.5 m behind the hitch, `tongue_share` of its weight on the
// hitch.
inline VehicleParams with_caravan(double tongue_share = 0.01) {
    VehicleParams p = e92_m3();
    p.trailer.mass_kg = 1400;
    p.trailer.yaw_inertia_kgm2 = 3200;
    p.trailer.hitch_to_axle_m = 3.5;
    p.trailer.hitch_to_cg_m = 3.5 * (1 - tongue_share);
    p.trailer.cornering_stiffness_n_per_rad = 80000;
    return p;
}

inline VehicleParams unbraked(VehicleParams p) {
    p.trailer.braked = 0;
    return p;
}

// Along its drawbar.
inline double trailer_speed(const Car& car) {
    return car.state.body.vx * std::cos(car.state.trailer.articulation_rad) + car.state.trailer.overrun_stroke_rate;
}

}  // namespace vehicle_dynamics::test
