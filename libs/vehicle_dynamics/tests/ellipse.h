// A tyre's friction ellipse, swept.
#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

#include "vehicle_dynamics/magic_formula.h"

namespace vehicle_dynamics::test {

// A tyre's largest friction-ellipse use, hypot(F_x / D_x, F_y / D_y) with D the pure curves' peaks on the same road,
// over a fine sweep of the slips (kappa -1..1 by 0.005, the slip angle -30..30 degrees by 0.25).
inline double fine_ellipse_excess(const TyreCoefficients& tyre, const TyreConditions& at) {
    const TyreConditions peak_at{
        .load_n = at.load_n, .camber_rad = at.camber_rad, .friction = at.friction, .speed_m_s = at.speed_m_s};
    const double peak_x = peak_longitudinal_force(tyre, peak_at);
    const double peak_y = peak_lateral_force(tyre, peak_at);
    double worst = 0;

    for (int k = -200; k <= 200; k++) {
        for (int a = -120; a <= 120; a++) {
            const TyreForce force = magic_formula(tyre, k * 0.005, a * 0.25 * std::numbers::pi / 180, at);
            worst = std::max(worst, std::hypot(force.longitudinal_n / peak_x, force.lateral_n / peak_y));
        }
    }

    return worst;
}

}  // namespace vehicle_dynamics::test
