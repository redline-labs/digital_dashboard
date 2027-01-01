// Whether a step of a Vehicle broke physics: invariants for a check on any run, which the vehicle keeps when it is
// right. It costs nothing when not used.
#pragma once

#include <cstdint>
#include <unordered_map>

#include "vehicle_dynamics/parameters.h"
#include "vehicle_dynamics/state.h"
#include "vehicle_dynamics/wheels.h"

namespace vehicle_dynamics {

class PhysicsCheck {
   public:
    explicit PhysicsCheck(const VehicleParams& params) : params_(params) {
    }

    // How much of the road's friction a step used, each at most 1.
    struct FrictionUse {
        // The car's acceleration over the ground (its velocity in the road's frame) against what can cause it:
        // m |a| <= kFrictionMargin (sum of max(D_x, D_y)) + 0.5 rho cd A v^2 + f_r m g cos(theta) + m g |sin(theta)|
        //          + a trailer's force on the hitch, D the tyres' peaks
        double car = 0;
        // The most-used tyre's friction ellipse, hypot(F_x / D_x, F_y / D_y), over what the measured tyre itself shows
        // on its test surface (tyre_ellipse_allowance).
        double tyre = 0;
    };
    static constexpr double kFrictionMargin = 1.025;  // (low-friction stops reach 0.991 of the peaks)

    // `before` and `after` are the vehicle's states around a step of dt seconds with the inputs `in`.
    FrictionUse friction_use(const VehicleState& before, const VehicleState& after, double dt, const VehicleInputs& in);

    // Whether a step created energy that no source gave. The kinetic energy and the tyres' carcasses' elastic energy
    // may rise only by the grade's pull, m g |sin(theta)| along the motion at the larger of the two ends, by the
    // engine's energy when the clutch went in over the step, and by the tolerance. Every other force only takes energy.
    // Not checked while the drive torque is positive, with a trailer (whose energy is not summed), and for the
    // vehicle's first step (its tyres carry no loads yet).
    struct EnergyUse {
        bool checked = false;
        double rise_j = 0;
        double sources_j = 0;
        double use = 0;  // (rise - sources) / the tolerance: at most 1
    };
    // Ten times the explicit integration's own gain per 1 ms step (below 0.05 J at 1.3 g, 1 rad/s and 200 km/h).
    static constexpr double kEnergyToleranceJ = 0.5;
    static constexpr double kEnergyToleranceStepSeconds = 1e-3;  // the step that tolerance is for
    EnergyUse energy_use(const VehicleState& before, const VehicleState& after, double dt,
                         const VehicleInputs& in) const;

    // Of the body's translation and yaw, the wheels' spin and, with the clutch in, the engine (J).
    double kinetic_energy_j(const VehicleState& state, double gear_ratio) const;
    // Of the tyres' carcasses: F^2 / 2C per tyre and direction (J).
    double carcass_energy_j(const VehicleState& state) const;

    // The most the measured tyre's combined force passes the ellipse of its own pure peaks on its test surface, at a
    // load, speed and camber (the other conditions in `at` are not read): 2 to 5.3 % for the Continental, most near 3
    // to 4 kN and at low speed. From a table filled as it is asked for, linear between its corners: never below the
    // excess at the point itself and at most 0.35 % above it.
    double tyre_ellipse_allowance(Wheel wheel, const TyreConditions& at);

   private:
    VehicleParams params_;
    std::unordered_map<uint64_t, double> ellipse_excess_;  // the table's corners (physics_check.cpp packs the key)
};

}  // namespace vehicle_dynamics
