// A steering with a variable ratio.
#pragma once

#include <array>

namespace vehicle_dynamics {

// The ratio (hand-wheel angle to road-wheel angle, :1) at a hand-wheel angle.
struct SteeringRatioPoint {
    double hand_wheel_deg;
    double ratio;
};

// The ratio over the hand-wheel angle, piecewise linear in |angle| and held beyond the first and last points. It is a
// secant ratio: the road-wheel angle is the hand-wheel angle over the ratio at that angle, not the integral of
// d(angle) / ratio.
struct SteeringRatioCurve {
    static constexpr int kMaxPoints = 12;
    std::array<SteeringRatioPoint, kMaxPoints> points{};
    int count = 0;

    double ratio_at(double hand_wheel_deg) const;
    double road_wheel_rad(double hand_wheel_rad) const;
};

}  // namespace vehicle_dynamics
