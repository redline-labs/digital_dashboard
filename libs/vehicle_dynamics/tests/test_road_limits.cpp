// The road's friction bounds the tyres and the car, on low-friction roads too, where the margins are smallest.
#include <algorithm>
#include <cmath>
#include <numbers>

#include "ellipse.h"
#include "mctest/test.h"
#include "rig.h"
#include "vehicle_dynamics/magic_formula.h"
#include "vehicle_dynamics/physics_check.h"

using namespace vehicle_dynamics;
using namespace vehicle_dynamics::test;

namespace {

// A stop on a low-friction road: what the driver and the brakes do at each millisecond.
struct LowFrictionStop {
    const char* name;
    double start_kmh;
    PerWheel<double> mu;
    double slope;
    void (*at)(int ms, Drive& inputs);
};

// A car settled on its tyres: below a micrometre a second and a microradian a second.
bool at_rest(const Car& car) {
    const BodyState& body = car.state.body;
    return std::hypot(body.vx, body.vy) < 1e-6 && std::abs(body.yaw_rate) < 1e-6;
}

// Only the right brakes act, and the car turns.
void brake_the_right_wheels_only(Drive& in) {
    in.held[Wheel::FL] = true;
    in.held[Wheel::RL] = true;
}

const LowFrictionStop kLowFrictionStops[] = {
    {"locked on glare ice (mu 0.07) from 45 km/h", 45, PerWheel<double>::all(0.07), 0,
     [](int, Drive& in) { in.pedal = 1; }},
    {"ABS-like on glare ice from 45 km/h", 45, PerWheel<double>::all(0.07), 0,
     [](int ms, Drive& in) {
         in.pedal = 0.5;
         cycle_brakes(ms, in);
     }},
    {"the right wheels locked on glare ice from 45 km/h: the car spins and slides sideways to rest", 45,
     PerWheel<double>::all(0.07), 0,
     [](int, Drive& in) {
         in.pedal = 1;
         brake_the_right_wheels_only(in);
     }},
    {"the right wheels locked on ice from 12 km/h, steered: a slow slide through the lateral model's lowest speeds", 12,
     PerWheel<double>::all(0.1), 0,
     [](int, Drive& in) {
         in.pedal = 1;
         in.steer_deg = 120;
         brake_the_right_wheels_only(in);
     }},
    {"braked hard in a bend on ice (mu 0.1) from 30 km/h", 30, PerWheel<double>::all(0.1), 0,
     [](int ms, Drive& in) {
         in.steer_deg = 60;
         in.pedal = ms < 300 ? 0 : 1;
     }},
    {"ABS-like on snow (mu 0.3) 10 % downhill from 60 km/h", 60, PerWheel<double>::all(0.3), -0.1,
     [](int ms, Drive& in) {
         in.pedal = 0.8;
         cycle_brakes(ms, in);
     }},
    {"locked on snow 10 % uphill from 40 km/h", 40, PerWheel<double>::all(0.3), 0.1,
     [](int, Drive& in) { in.pedal = 1; }},
    {"ABS-like on ice and snow split left to right from 50 km/h", 50, PerWheel<double>{0.07, 0.3, 0.07, 0.3}, 0,
     [](int ms, Drive& in) {
         in.pedal = 0.8;
         cycle_brakes(ms, in);
     }},
};

}  // namespace

// The road's friction bounds the car, whatever the brakes do: on low-friction roads (glare ice to snow,
// level, up and down a 10 % grade, split), in stops with the wheels locked, cycling and braked on one side only, a car
// that spins and slides sideways down to rest, at every millisecond (PhysicsCheck::friction_use)
// - the car's acceleration over the ground (from its velocity in the road's frame, so that no artefact of the body's
//   states escapes) is at most what the four tyres' friction, the drag, the rolling resistance and the grade can give:
//   m |a| <= sum max(D_x, D_y) + 0.5 rho cd A v^2 + f_r m g cos(theta) + m g |sin(theta)|, D = mu F_z the pure curves'
//   peaks at the tyre's load (Pacejka 4.3.2), with a 2.5 % margin (measured up to 0.99 of the peaks);
// - no tyre passes its friction ellipse, (F_x / D_x)^2 + (F_y / D_y)^2 <= 1, by more than the measured tyre does on its
//   test surface, 4.7 % (tyre_combined_force_stays_within_the_friction_ellipse; measured up to 1.028);
// down to rest on the tyres' carcasses, with no allowance for a capture (the vehicle has none).
// And the brakes, the tyres against their slip, the drag and the rolling resistance only take energy: the kinetic
// energy
// (translation, yaw, the wheels' spin) and the carcasses' never rise in a step by more than the grade's pull gives and
// the explicit integration's tolerance (PhysicsCheck::energy_use).
TEST(vehicle_low_friction_stops_stay_within_the_road_friction_and_create_no_energy) {
    for (const LowFrictionStop& stop : kLowFrictionStops) {
        Car car;
        PhysicsCheck check(car.params());
        car.init(stop.start_kmh);
        double worst_car = 0;
        double worst_tyre = 0;
        double worst_j = -1e9;
        int checked = 0;

        for (int ms = 0; ms < 40000; ms++) {
            Drive inputs;
            inputs.mu = stop.mu;
            inputs.slope = stop.slope;
            stop.at(ms, inputs);

            const VehicleState before = car.state;
            car.step(kStepSeconds, inputs);
            const PhysicsCheck::FrictionUse use = check.friction_use(before, car.state, kStepSeconds, inputs);
            worst_car = std::max(worst_car, use.car);
            worst_tyre = std::max(worst_tyre, use.tyre);
            const PhysicsCheck::EnergyUse energy = check.energy_use(before, car.state, kStepSeconds, inputs);
            checked += energy.checked ? 1 : 0;
            worst_j = std::max(worst_j, energy.rise_j - energy.sources_j);

            if (at_rest(car)) {
                break;
            }
        }

        CHECK(worst_car <= 1);
        CHECK(worst_tyre <= 1);
        CHECK(checked > 100);
        CHECK(worst_j <= PhysicsCheck::kEnergyToleranceJ);
    }
}

// No road exceeds what the measured tyre itself shows. The vehicle's front and
// rear tyres as the vehicle runs them (its sliding friction and cornering stiffness scales, upright) on roads from the
// dry (mu 1 of the road, 0.8 of the test surface) to glare ice (0.02) pass their friction ellipse by no more than the
// measured tyre does on its test surface at the same load and speed (to 1e-4, the sweep's rounding). The test surface's
// own excess is 2 to 5.3 %: largest at 3 to 4.3 kN and at walking pace, the 5.1 % a dry road shows at 1 m/s within it
// (at 10 m/s the excess is 4.7 %). On glare ice this holds by the
// library's extension of MF 6.1, the zero-slip forces saturating with the friction: as published, the vertical shifts
// (conicity, ply steer) passed it by up to 0.55 % at 9 kN and 40 m/s. Cambered (-2 degrees, both tyres) the residual of
// the camber's horizontal shift, whose camber stiffness K_yg0 has no friction factor in MF 6.1, is held: at most 0.05 %
// past the test surface on the dry road and 0.5 % on the wet, snowy and icy ones (mu 0.5 to 0.1), 1.6 % (front) and 2.9
// % (rear) on glare ice at 6 kN and walking pace
// (as published 0.8 % on the dry road and 30 % on glare ice).
TEST(tyre_no_road_passes_the_test_surfaces_ellipse_excess) {
    const VehicleParams params = e92_m3();
    double cambered_dry_past = -1;
    double cambered_low_past = -1;
    double cambered_glare_ice_past = -1;

    for (bool rear : {false, true}) {
        const TyreCoefficients& tyre = rear ? params.tyre_rear : params.tyre_front;
        double largest_test = 0;

        for (double camber_deg : {0.0, -2.0}) {
            const double camber_rad = camber_deg * std::numbers::pi / 180;
            for (double load_n : {1500.0, 3000.0, 4300.0, 6000.0, 9000.0}) {
                for (double speed : {0.5, 1.0, 10.0, 40.0}) {
                    if (camber_deg != 0 && (load_n < 3000 || speed == 1.0)) {
                        continue;  // (the cambered residual is largest at high load and low speed)
                    }

                    const double test_surface = fine_ellipse_excess(
                        tyre,
                        TyreConditions{.load_n = load_n, .camber_rad = camber_rad, .friction = 1, .speed_m_s = speed});
                    if (camber_deg == 0) {
                        largest_test = std::max(largest_test, test_surface);
                        CHECK(test_surface > 1.02 && test_surface < 1.055);
                    }

                    for (double mu : {1.0, 0.95, 0.5, 0.1, 0.02}) {
                        const TyreConditions road{
                            .load_n = load_n,
                            .camber_rad = camber_rad,
                            .friction = mu * params.tyre_road_friction,
                            .sliding = params.tyre_road_sliding,
                            .cornering_stiffness_scale =
                                rear ? params.cornering_stiffness_scale_rear : params.cornering_stiffness_scale_front,
                            .speed_m_s = speed};
                        const double past = fine_ellipse_excess(tyre, road) - test_surface;
                        if (camber_deg == 0) {
                            CHECK(past <= 1e-4);
                        } else if (mu >= 0.95) {
                            cambered_dry_past = std::max(cambered_dry_past, past);
                        } else if (mu >= 0.1) {
                            cambered_low_past = std::max(cambered_low_past, past);
                        } else {
                            cambered_glare_ice_past = std::max(cambered_glare_ice_past, past);
                        }
                    }
                }
            }
        }

        CHECK(largest_test > 1.045);
    }

    // the camber's residual, an open deviation of MF 6.1, held so that it does not
    // grow unseen
    CHECK(cambered_dry_past < 0.0005);
    CHECK(cambered_low_past < 0.005);
    CHECK(cambered_glare_ice_past > 0.01 && cambered_glare_ice_past < 0.032);
}
