#include "loads.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "vehicle_dynamics/constants.h"

namespace vehicle_dynamics::internal {

namespace {

// What keeps a stiffness finite for a gradient of 0, a rigid body (rad per g).
constexpr double kLeastGradient = 1e-9;

struct AxleLoads {
    double front_n;
    double rear_n;
};

// Each axle's share of the weight's component normal to the road, from the centre of gravity's position. The component
// along the road is the slope's pull, whose load transfer comes with the specific force.
AxleLoads static_axle_loads(const VehicleParams& P, const TrailerState& trailer, double cos_slope) {
    const double cg_to_rear = P.wheelbase_m - P.cg_to_front_axle_m;
    const double normal_weight_n = P.mass_kg * kStandardGravity * cos_slope;
    double front_wheel_n = normal_weight_n * cg_to_rear / P.wheelbase_m / 2;
    double rear_wheel_n = normal_weight_n * P.cg_to_front_axle_m / P.wheelbase_m / 2;

    // the trailer's tongue weight on the hitch, behind the rear axle: on the rear axle with its lever about the front
    // one, and off the front axle; with its change as the trailer brakes or is pulled (the last sub-step's)
    if (P.has_trailer()) {
        const TrailerParams& T = P.trailer;
        const double tongue_n =
            T.mass_kg * kStandardGravity * cos_slope * (T.hitch_to_axle_m - T.hitch_to_cg_m) / T.hitch_to_axle_m +
            trailer.tongue_change_n;
        const double behind_rear_axle_m = P.hitch_behind_cg_m - cg_to_rear;
        front_wheel_n -= tongue_n * behind_rear_axle_m / P.wheelbase_m / 2;
        rear_wheel_n += tongue_n * (P.wheelbase_m + behind_rear_axle_m) / P.wheelbase_m / 2;
    }

    return {.front_n = 2 * front_wheel_n, .rear_n = 2 * rear_wheel_n};
}

// The static loads and the downforce, moved by the longitudinal acceleration: the anti-pitch share at once, the rest
// through the pitch springs and dampers.
AxleLoads axle_loads(const VehicleParams& P, const BodyState& body, const TrailerState& trailer, double cos_slope) {
    const AxleLoads at_rest = static_axle_loads(P, trailer, cos_slope);
    const double dynamic_pressure = 0.5 * P.air_density_kg_m3 * body.vx * body.vx;
    const double front_static_n = at_rest.front_n + dynamic_pressure * P.downforce_area_front_m2;
    const double rear_static_n = at_rest.rear_n + dynamic_pressure * P.downforce_area_rear_m2;

    const double pitch_stiffness = (1 - P.anti_pitch_share) * P.mass_kg * P.cg_height_m * kStandardGravity /
                                   std::max(P.pitch_gradient_deg_per_g * std::numbers::pi / 180, kLeastGradient);
    const double pitch_moment =
        pitch_stiffness *
        (body.pitch + 2 * P.pitch_damping_ratio / angular_frequency(P.pitch_frequency_hz) * body.pitch_rate);
    const double to_front_n =
        (-P.anti_pitch_share * P.mass_kg * P.cg_height_m * pitching_specific_force_x(P, body, trailer) + pitch_moment) /
        P.wheelbase_m;
    // (a hitch that pulled the car up by more than its weight would leave it no load at all)
    const double total_n = std::max(0.0, front_static_n + rear_static_n);
    const double front_n = std::clamp(front_static_n + to_front_n, 0.0, total_n);
    return {.front_n = front_n, .rear_n = total_n - front_n};
}

// What the lateral acceleration moves from each axle's left wheel to its right one: the axle's mass share over its roll
// centre at once, the rest through the roll springs and dampers, above the roll axis (its height under the centre of
// gravity), shared by the roll stiffness.
AxleLoads lateral_transfer(const VehicleParams& P, const BodyState& body) {
    const double cg_to_rear = P.wheelbase_m - P.cg_to_front_axle_m;
    const double roll_axis_height_m =
        P.roll_centre_height_front_m +
        (P.roll_centre_height_rear_m - P.roll_centre_height_front_m) * P.cg_to_front_axle_m / P.wheelbase_m;
    const double roll_stiffness = P.mass_kg * kStandardGravity * (P.cg_height_m - roll_axis_height_m) /
                                  std::max(P.roll_gradient_deg_per_g * std::numbers::pi / 180, kLeastGradient);
    const double roll_moment =
        roll_stiffness *
        (body.roll + 2 * P.roll_damping_ratio / angular_frequency(P.roll_frequency_hz) * body.roll_rate);
    return {.front_n = (P.mass_kg * cg_to_rear / P.wheelbase_m * body.ay * P.roll_centre_height_front_m +
                        P.roll_stiffness_front_share * roll_moment) /
                       P.track_front_m,
            .rear_n = (P.mass_kg * P.cg_to_front_axle_m / P.wheelbase_m * body.ay * P.roll_centre_height_rear_m +
                       (1 - P.roll_stiffness_front_share) * roll_moment) /
                      P.track_rear_m};
}

}  // namespace

double angular_frequency(double frequency_hz) {
    constexpr double kLeastHz = 0.1;
    return 2 * std::numbers::pi * std::max(frequency_hz, kLeastHz);
}

double steady_roll_rad(const VehicleParams& P, double ay) {
    return P.roll_gradient_deg_per_g * std::numbers::pi / 180 * ay / kStandardGravity;
}

double steady_pitch_rad(const VehicleParams& P, double specific_force_x) {
    return -P.pitch_gradient_deg_per_g * std::numbers::pi / 180 * specific_force_x / kStandardGravity;
}

double pitching_specific_force_x(const VehicleParams& P, const BodyState& body, const TrailerState& trailer) {
    if (!P.has_trailer() || !(P.cg_height_m > 0)) {
        return body.specific_force_x;
    }

    const double hitch_x_n = trailer.hitch_lateral_n * std::sin(trailer.articulation_rad) -
                             trailer.hitch_longitudinal_n * std::cos(trailer.articulation_rad);
    return body.specific_force_x - hitch_x_n * P.hitch_height_m / (P.mass_kg * P.cg_height_m);
}

// A wheel that would carry less than nothing lifts off, and its axle's load rests on the other wheel.
PerWheel<double> wheel_loads(const VehicleParams& P, const BodyState& body, const TrailerState& trailer,
                             double cos_slope) {
    const AxleLoads axle = axle_loads(P, body, trailer, cos_slope);
    const AxleLoads to_right = lateral_transfer(P, body);
    const double front_left_n = std::clamp(axle.front_n / 2 - to_right.front_n, 0.0, axle.front_n);
    const double rear_left_n = std::clamp(axle.rear_n / 2 - to_right.rear_n, 0.0, axle.rear_n);
    return {{front_left_n, axle.front_n - front_left_n, rear_left_n, axle.rear_n - rear_left_n}};
}

}  // namespace vehicle_dynamics::internal
