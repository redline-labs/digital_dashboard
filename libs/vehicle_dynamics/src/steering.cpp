#include "vehicle_dynamics/steering.h"

#include <cmath>
#include <numbers>

#include "curve.h"

namespace vehicle_dynamics {

double SteeringRatioCurve::ratio_at(double hand_wheel_deg) const {
    const std::span<const SteeringRatioPoint> curve(points.data(), static_cast<std::size_t>(count));
    return internal::interpolate(curve, &SteeringRatioPoint::hand_wheel_deg, &SteeringRatioPoint::ratio,
                                 std::abs(hand_wheel_deg));
}

double SteeringRatioCurve::road_wheel_rad(double hand_wheel_rad) const {
    return hand_wheel_rad / ratio_at(hand_wheel_rad * 180 / std::numbers::pi);
}

}  // namespace vehicle_dynamics
