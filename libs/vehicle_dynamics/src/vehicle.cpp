#include "vehicle_dynamics/vehicle.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <stdexcept>
#include <string>

#include "body_step.h"
#include "loads.h"
#include "vehicle_dynamics/constants.h"

namespace vehicle_dynamics {

namespace {

template <class T>
bool same_bytes(const T& a, const T& b) {
    return std::memcmp(&a, &b, sizeof(T)) == 0;
}

}  // namespace

Vehicle::Vehicle(const VehicleParams& params) : params_(params) {
    if (const std::string why = params.unusable(); !why.empty()) {
        throw std::invalid_argument("vehicle: " + why);
    }

    init(0);
}

void Vehicle::init(double speed_kmh) {
    state_ = {};
    state_.body.vx = speed_kmh / 3.6;
    state_.omega_rad_s = PerWheel<double>::all(state_.body.vx / params_.tyre_radius_m);

    // a braked trailer's drawbar drawn out, its end stop's buffer pressed by the return spring's preload
    const TrailerParams& trailer = params_.trailer;
    if (params_.has_trailer() && trailer.braked == 1) {
        state_.trailer.overrun_stroke_m =
            -trailer.overrun_threshold * trailer.mass_kg * kStandardGravity / trailer.overrun_stop_n_per_m;
    }
}

PerWheel<double> Vehicle::wheel_loads(double cos_slope) const {
    return internal::wheel_loads(params_, state_.body, state_.trailer, cos_slope);
}

// A car at rest whose body has as good as settled on its springs is put at its steady roll and pitch: their geometric
// decay would take a minute or more to reach a fixed point in floating point, and until then every step would run in
// full. 1e-9 rad (and rad/s) is far below what the loads (about 0.3 N) or an accelerometer (1e-8 m/s^2) resolve.
void Vehicle::settle_body_at_rest() {
    constexpr double kSettledRad = 1e-9;
    BodyState& body = state_.body;
    const double roll_rad = internal::steady_roll_rad(params_, body.ay);
    const double pitch_rad =
        internal::steady_pitch_rad(params_, internal::pitching_specific_force_x(params_, body, state_.trailer));
    const bool wheels_stand = std::ranges::all_of(state_.omega_rad_s.items, [](double omega) { return omega == 0; });
    const bool settled = std::abs(body.roll - roll_rad) < kSettledRad && std::abs(body.roll_rate) < kSettledRad &&
                         std::abs(body.pitch - pitch_rad) < kSettledRad && std::abs(body.pitch_rate) < kSettledRad;
    if (!wheels_stand || !settled) {
        return;
    }

    // (an angle already there is left alone: its steady value may be the other zero, -0 to its +0)
    auto settle = [](double& value, double steady) {
        if (value != steady) {
            value = steady;
        }
    };
    settle(body.roll, roll_rad);
    settle(body.roll_rate, 0);
    settle(body.pitch, pitch_rad);
    settle(body.pitch_rate, 0);
}

// The brakes enter a step only through the wheels' friction: a wheel its friction held at rest needs only the torque it
// held with, and any higher one holds it the same.
bool Vehicle::stands_as_before(const Rest::Start& start, const PerWheel<double>& brake_torque_nm) const {
    if (!rest_.valid || !same_bytes(start, rest_.start)) {
        return false;
    }

    if (rest_.brakes_exactly) {
        return same_bytes(brake_torque_nm, rest_.brake_torque_nm);
    }

    return std::ranges::all_of(kWheels, [&](Wheel wheel) { return brake_torque_nm[wheel] >= rest_.least_nm[wheel]; });
}

void Vehicle::step(double dt, const VehicleInputs& in, int substeps) {
    const int count = std::max(1, substeps);
    state_.steer_wheel_rad = in.steer_deg * std::numbers::pi / 180;
    settle_body_at_rest();

    const Rest::Start start{.dt = dt,
                            .substeps = static_cast<double>(count),
                            .drive_torque_nm = in.drive_torque_nm,
                            .throttle = in.throttle,
                            .gear_ratio = in.gear_ratio,
                            .reverse = in.reverse ? 1.0 : 0.0,
                            .slope = in.slope,
                            .mu = in.mu,
                            .state = state_};
    if (stands_as_before(start, in.brake_torque_nm)) {
        return;
    }

    const internal::BrakesInStep brakes = internal::step_wheels_and_body(params_, state_, dt, in, count);
    rest_ = {.valid = same_bytes(state_, start.state),
             .brakes_exactly = brakes.exactly,
             .least_nm = brakes.least_nm,
             .brake_torque_nm = in.brake_torque_nm,
             .start = start};
}

}  // namespace vehicle_dynamics
