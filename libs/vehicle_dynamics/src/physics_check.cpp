#include "vehicle_dynamics/physics_check.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

#include "body_step.h"
#include "spin.h"
#include "vehicle_dynamics/constants.h"
#include "vehicle_dynamics/magic_formula.h"
#include "vehicle_dynamics/tyre_transient.h"

namespace vehicle_dynamics {

using internal::clutch_in;
using internal::tyre_of;

namespace {

constexpr double kDegree = std::numbers::pi / 180;

// A pair of slips and how much of the friction ellipse the tyre uses there.
struct EllipsePoint {
    double use = 0;
    double kappa = 0;
    double alpha_rad = 0;
};

// The measured tyre on its test surface (friction 1, its own sliding and cornering stiffness).
class TestSurface {
   public:
    TestSurface(const TyreCoefficients& tyre, const TyreConditions& at)
        : tyre_(tyre), at_(at), peak_x_(peak_longitudinal_force(tyre, at)), peak_y_(peak_lateral_force(tyre, at)) {
    }

    // The largest use over slips of -1..1 and slip angles of +-30 degrees: a sweep, then a search from its best points.
    // The use is smooth about its peaks, so the search finds the sweep's peak to well below 1e-4.
    double excess() const {
        if (!(peak_x_ > 0 && peak_y_ > 0)) {
            return 1;
        }

        const std::array<EllipsePoint, 5> best = sweep();
        double excess = best.front().use;
        for (const EllipsePoint& point : best) {
            excess = std::max(excess, climb(point).use);
        }

        return excess;
    }

   private:
    EllipsePoint at(double kappa, double alpha_rad) const {
        const TyreForce force = magic_formula(tyre_, kappa, alpha_rad, at_);
        return {.use = std::hypot(force.longitudinal_n / peak_x_, force.lateral_n / peak_y_),
                .kappa = kappa,
                .alpha_rad = alpha_rad};
    }

    std::array<EllipsePoint, 5> sweep() const {
        std::array<EllipsePoint, 5> best{};
        for (int k = -20; k <= 20; k++) {
            for (int a = -15; a <= 15; a++) {
                const EllipsePoint point = at(k * 0.05, a * 2 * kDegree);
                if (point.use > best.back().use) {
                    best.back() = point;
                    std::ranges::sort(best, std::ranges::greater{}, &EllipsePoint::use);
                }
            }
        }

        return best;
    }

    // A compass search, its steps halved down to 1e-6 and 4e-5 degrees.
    EllipsePoint climb(EllipsePoint point) const {
        double kappa_step = 0.025;
        double alpha_step = 1 * kDegree;
        while (kappa_step > 1e-6) {
            bool moved = false;
            for (const auto& [dk, da] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
                const EllipsePoint next =
                    at(std::clamp(point.kappa + dk * kappa_step, -1.0, 1.0),
                       std::clamp(point.alpha_rad + da * alpha_step, -30 * kDegree, 30 * kDegree));
                if (next.use > point.use) {
                    point = next;
                    moved = true;
                }
            }
            if (!moved) {
                kappa_step /= 2;
                alpha_step /= 2;
            }
        }

        return point;
    }

    const TyreCoefficients& tyre_;
    TyreConditions at_;
    double peak_x_;
    double peak_y_;
};

// The allowance's table. Its interpolation lies within 0.012 % below the excess at the point itself and 0.3 % above it:
// the tolerance covers what it may fall short by.
constexpr double kLoadStepN = 500;
constexpr double kCamberStepRad = 0.01;
constexpr std::array<double, 9> kSpeeds = {0, 0.5, 1, 2, 5, 10, 20, 40, 80};  // m/s; held above
constexpr double kTableTolerance = 1.0002;

// Where a value lies between two corners of an axis.
struct Cell {
    int64_t index;
    double share;  // of the corner above

    double weight(int64_t corner) const {
        return corner == index ? 1 - share : share;
    }
};

Cell even_cell(double value, double step) {
    const auto index = static_cast<int64_t>(std::floor(value / step));
    return {.index = index, .share = value / step - static_cast<double>(index)};
}

Cell speed_cell(double speed) {
    const auto above = std::upper_bound(kSpeeds.begin(), kSpeeds.end() - 1, speed);
    const auto index = static_cast<std::size_t>(above - kSpeeds.begin()) - 1;
    return {.index = static_cast<int64_t>(index),
            .share = (speed - kSpeeds[index]) / (kSpeeds[index + 1] - kSpeeds[index])};
}

// 1 bit for the axle, 1 for the side, 20 for the load, 4 for the speed, the rest for the camber, which may be negative.
uint64_t corner_key(Wheel wheel, int64_t load, int64_t speed, int64_t camber) {
    constexpr int64_t kCamberOffset = 1 << 20;
    return (is_rear(wheel) ? 1u : 0u) | (is_right_side(wheel) ? 2u : 0u) |
           (static_cast<uint64_t>(load) & 0xFFFFF) << 2 | static_cast<uint64_t>(speed) << 22 |
           static_cast<uint64_t>(camber + kCamberOffset) << 26;
}

}  // namespace

double PhysicsCheck::tyre_ellipse_allowance(Wheel wheel, const TyreConditions& at) {
    const Cell load = even_cell(std::max(0.0, at.load_n), kLoadStepN);
    const Cell speed = speed_cell(std::min(std::abs(at.speed_m_s), kSpeeds.back()));
    const Cell camber = even_cell(at.camber_rad, kCamberStepRad);
    auto corner = [&](int64_t i, int64_t j, int64_t c) {
        const auto [found, is_new] = ellipse_excess_.try_emplace(corner_key(wheel, i, j, c), 0.0);
        if (is_new) {
            const TyreConditions there{.load_n = static_cast<double>(i) * kLoadStepN,
                                       .camber_rad = static_cast<double>(c) * kCamberStepRad,
                                       .speed_m_s = kSpeeds[static_cast<std::size_t>(j)],
                                       .fitted_on = is_right_side(wheel) ? TyreSide::kRight : TyreSide::kLeft};
            found->second = TestSurface(tyre_of(params_, wheel), there).excess();
        }

        return found->second;
    };

    double allowance = 0;
    for (int64_t i = load.index; i <= load.index + 1; i++) {
        for (int64_t j = speed.index; j <= speed.index + 1; j++) {
            for (int64_t c = camber.index; c <= camber.index + 1; c++) {
                allowance += load.weight(i) * speed.weight(j) * camber.weight(c) * corner(i, j, c);
            }
        }
    }

    return allowance * kTableTolerance;
}

PhysicsCheck::FrictionUse PhysicsCheck::friction_use(const VehicleState& before, const VehicleState& after, double dt,
                                                     const VehicleInputs& in) {
    const VehicleParams& P = params_;
    const BodyState& from = before.body;
    const BodyState& to = after.body;

    FrictionUse use;
    double friction_n = 0;
    for (Wheel wheel : kWheels) {
        const TyreState& state = after.tyre[wheel];
        TyreConditions at = internal::road_conditions(P, wheel, in.mu[wheel]);
        at.load_n = state.load_n;
        at.camber_rad = state.camber_rad;
        at.speed_m_s = state.ground_speed_m_s;
        const double peak_x = peak_longitudinal_force(tyre_of(P, wheel), at);
        const double peak_y = peak_lateral_force(tyre_of(P, wheel), at);
        friction_n += std::max(peak_x, peak_y);
        if (peak_x > 0 && peak_y > 0) {
            const double used = std::hypot(state.longitudinal_n / peak_x, state.lateral_n / peak_y);
            use.tyre = std::max(use.tyre, used / tyre_ellipse_allowance(wheel, at));
        }
    }

    // the velocities in the road's frame, the body turned by the mean yaw rate over the step (the heading before it 0)
    const double turned = (from.yaw_rate + to.yaw_rate) / 2 * dt;
    const double ax = (to.vx * std::cos(turned) - to.vy * std::sin(turned) - from.vx) / dt;
    const double ay = (to.vx * std::sin(turned) + to.vy * std::cos(turned) - from.vy) / dt;
    const double speed = std::hypot(from.vx, from.vy);
    const double slope_rad = std::atan(in.slope);
    const double limit_n = kFrictionMargin * friction_n + 0.5 * P.air_density_kg_m3 * P.drag_area_m2 * speed * speed +
                           P.rolling_resistance * P.mass_kg * kStandardGravity * std::cos(slope_rad) +
                           P.mass_kg * kStandardGravity * std::abs(std::sin(slope_rad)) +
                           after.trailer.hitch_step_mean_n;
    use.car = P.mass_kg * std::hypot(ax, ay) / limit_n;
    return use;
}

namespace {

double engine_energy_j(const VehicleParams& P, const PerWheel<double>& omega_rad_s, double gear_ratio) {
    const double engine_omega = (omega_rad_s[Wheel::RL] + omega_rad_s[Wheel::RR]) / 2 * gear_ratio;
    return clutch_in(P, omega_rad_s, gear_ratio) ? 0.5 * P.engine.inertia_kgm2 * engine_omega * engine_omega : 0;
}

}  // namespace

double PhysicsCheck::kinetic_energy_j(const VehicleState& state, double gear_ratio) const {
    const VehicleParams& P = params_;
    const BodyState& body = state.body;
    double energy = 0.5 * P.mass_kg * (body.vx * body.vx + body.vy * body.vy) +
                    0.5 * P.yaw_inertia_kgm2 * body.yaw_rate * body.yaw_rate;
    for (double omega : state.omega_rad_s.items) {
        energy += 0.5 * P.wheel_inertia_kgm2 * omega * omega;
    }

    return energy + engine_energy_j(P, state.omega_rad_s, gear_ratio);
}

double PhysicsCheck::carcass_energy_j(const VehicleState& state) const {
    double energy = 0;
    for (Wheel wheel : kWheels) {
        const TyreState& tyre = state.tyre[wheel];
        TyreConditions at = internal::road_conditions(params_, wheel, 1);
        at.load_n = tyre.load_n;
        at.camber_rad = tyre.camber_rad;
        const CarcassStiffness c = carcass_stiffness(tyre_of(params_, wheel), at);
        if (c.longitudinal_n_per_m > 0 && c.lateral_n_per_m > 0) {
            // (the lengths times the scale: the carcass that much softer)
            energy += 0.5 * params_.tyre_relaxation_scale *
                      (tyre.carcass_longitudinal_n * tyre.carcass_longitudinal_n / c.longitudinal_n_per_m +
                       tyre.carcass_lateral_n * tyre.carcass_lateral_n / c.lateral_n_per_m);
        }
    }

    return energy;
}

PhysicsCheck::EnergyUse PhysicsCheck::energy_use(const VehicleState& before, const VehicleState& after, double dt,
                                                 const VehicleInputs& in) const {
    const VehicleParams& P = params_;
    const bool first_step = std::ranges::all_of(before.tyre.items, [](const TyreState& t) { return t.load_n == 0; });
    if (internal::axle_drive_torque_nm(P, in) > 0 || P.has_trailer() || first_step) {
        return {};
    }

    const double sin_slope = std::sin(std::atan(in.slope));
    const double grade_power_w =
        P.mass_kg * kStandardGravity * std::max({0.0, -sin_slope * before.body.vx, -sin_slope * after.body.vx});
    const bool engaged =
        !clutch_in(P, before.omega_rad_s, in.gear_ratio) && clutch_in(P, after.omega_rad_s, in.gear_ratio);

    EnergyUse use{.checked = true};
    use.rise_j = kinetic_energy_j(after, in.gear_ratio) + carcass_energy_j(after) -
                 kinetic_energy_j(before, in.gear_ratio) - carcass_energy_j(before);
    use.sources_j = grade_power_w * dt + (engaged ? engine_energy_j(P, after.omega_rad_s, in.gear_ratio) : 0);
    // (the integration's own gain is per sub-step: the tolerance goes with the step's length)
    use.use = (use.rise_j - use.sources_j) / (kEnergyToleranceJ * dt / kEnergyToleranceStepSeconds);
    return use;
}

}  // namespace vehicle_dynamics
