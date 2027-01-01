// The integration: the stiff modes at the sub-step, the steps skipped at rest, and finite states under random inputs.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <random>

#include "mctest/test.h"
#include "rig.h"
#include "vehicle_dynamics/constants.h"
#include "vehicle_dynamics/magic_formula.h"
#include "vehicle_dynamics/tyre_transient.h"

using namespace vehicle_dynamics;
using namespace vehicle_dynamics::test;

// The carcasses' stiff modes at the body's sub-step (h = 0.1 ms: car.cpp's 10 a millisecond; a caller stepping finer
// gets finer ones), from their closed forms over the tyres' loads (1 to 9.5 kN) and roads (the test surface to glare
// ice): the wheel's wind-up against its carcass, omega = sqrt(C R^2 / J), which the wheel's step (the force at the
// contact slip moved first) takes symplectically, stable for h omega < 2; and at rest a free wheel's spin decaying
// against its tyre's low-speed damping, lambda = k R^2 / J (carcass_damping's k; through the formula the damper is
// k times the curve's slope over its zero-slip stiffness, at most k), explicit, stable for h lambda < 2 and free of
// overshoot for h lambda <= 1. Measured: h omega at most 0.017 (a margin of 116 to the limit), h lambda at most 0.32 at
// 9.5 kN (a margin of 6.2 to the limit, 3.1 to overshoot). The contact slips' own lag is integrated exactly, and the
// body's modes on its tyres are slower (its carcass modes about 4 Hz, their damping about 55 /s). And the damper at
// work: a free front wheel at rest, set spinning at 1 rad/s, comes to rest against its tyre without turning back.
TEST(vehicle_carcass_modes_are_stable_at_the_body_sub_step) {
    const VehicleParams params = e92_m3();
    constexpr double kSubstepS = kStepSeconds / Vehicle::kSubstepsPerMillisecond;
    double largest_windup = 0;
    double largest_decay = 0;

    for (bool rear : {false, true}) {
        const TyreCoefficients& tyre = rear ? params.tyre_rear : params.tyre_front;
        for (double load_n = 1000; load_n <= 9500; load_n += 500) {
            for (double friction : {1.0, 0.8, 0.1, 0.016}) {
                const TyreConditions at{.load_n = load_n,
                                        .friction = friction,
                                        .cornering_stiffness_scale = rear ? params.cornering_stiffness_scale_rear
                                                                          : params.cornering_stiffness_scale_front};
                const CarcassStiffness c = carcass_stiffness(tyre, at);
                const CarcassDamping k = carcass_damping(tyre, at, params.tyre_relaxation_scale);
                const double r2_over_j = params.tyre_radius_m * params.tyre_radius_m / params.wheel_inertia_kgm2;
                largest_windup = std::max(largest_windup, kSubstepS * std::sqrt(c.longitudinal_n_per_m * r2_over_j));
                largest_decay = std::max(largest_decay, kSubstepS * k.longitudinal_n_s_per_m * r2_over_j);
            }
        }
    }

    CHECK(largest_windup < 0.02);
    CHECK(largest_decay < 0.4);

    Car car;
    car.init(0);
    car.state.omega_rad_s[Wheel::FL] = 1;
    bool turned_back = false;
    for (int ms = 0; ms < 500; ms++) {
        car.step(kStepSeconds, Drive{});
        turned_back = turned_back || car.state.omega_rad_s[Wheel::FL] < 0;
    }

    CHECK(!turned_back);
    CHECK(car.state.omega_rad_s[Wheel::FL] == 0);
}

// Skipping the steps that start at rest is exact: the car is, byte for byte at every millisecond, the one whose state
// is carried into a new car before each step, which has no memory of a standstill and so runs every sub-step. The drive
// goes through what skipping must get right: held on the brakes while their pressure builds and then falls, released,
// steering at rest, a drive torque that sets the car off from rest, a stop, a drive torque the brakes hold and then one
// they no longer hold, and a stop on a slope.
TEST(vehicle_skipping_the_steps_at_rest_changes_nothing) {
    struct Phase {
        int until_ms;
        double pedal;
        double steer_deg;
        double drive_torque_nm;
        double slope;
    };
    constexpr Phase kPhases[] = {
        {1500, 0.3, 0, 0, 0},    {2500, 0.15, 0, 0, 0}, {3000, 0, 90, 0, 0},
        {3500, 0, 0, 0, 0},      {4000, 0, 0, 1500, 0}, {5000, 0.6, 0, 0, 0},
        {6000, 0.3, 0, 1500, 0}, {7500, 0, 0, 1500, 0}, {12000, 0.5, 0, 0, 0.1},
    };

    Car skipping;
    skipping.init(0);
    Car reference;
    reference.init(0);
    bool same_every_ms = true;
    PerWheel<double> held_caliper_bar{};
    PerWheel<double> phase_end_vx{};  // FL: set off, FR: stopped, RL: held against the torque, RR: driven off
    int phase = 0;

    for (int ms = 0; ms < kPhases[std::size(kPhases) - 1].until_ms; ms++) {
        while (ms >= kPhases[phase].until_ms) {
            phase++;
        }

        Drive inputs;
        inputs.pedal = kPhases[phase].pedal;
        inputs.steer_deg = kPhases[phase].steer_deg;
        inputs.drive_torque_nm = kPhases[phase].drive_torque_nm;
        inputs.slope = kPhases[phase].slope;

        skipping.step(kStepSeconds, inputs);

        Car fresh;
        fresh.state = reference.state;
        fresh.caliper_bar = reference.caliper_bar;
        fresh.step(kStepSeconds, inputs);
        reference = fresh;
        same_every_ms = same_every_ms && std::memcmp(&skipping.state, &reference.state, sizeof(VehicleState)) == 0;

        if (ms == 1499) {
            for (Wheel wheel : kWheels) {
                held_caliper_bar[wheel] = skipping.caliper_bar[wheel];
            }
        }

        const double vx = skipping.state.body.vx;
        if (ms == 1499 || ms == 3499) {
            CHECK(std::abs(vx) < 1e-9);  // at rest (the steering turns the deflected tyres' forces a little)
        }

        phase_end_vx[Wheel::FL] = ms == 3999 ? vx : phase_end_vx[Wheel::FL];
        phase_end_vx[Wheel::FR] = ms == 4999 ? vx : phase_end_vx[Wheel::FR];
        phase_end_vx[Wheel::RL] = ms == 5999 ? vx : phase_end_vx[Wheel::RL];
        phase_end_vx[Wheel::RR] = ms == 7499 ? vx : phase_end_vx[Wheel::RR];
    }

    CHECK(same_every_ms);
    CHECK(held_caliper_bar[Wheel::FL] > 10);          // the brakes did hold the car
    CHECK(phase_end_vx[Wheel::FL] > 0.5);             // the torque set the car off
    CHECK(std::abs(phase_end_vx[Wheel::FR]) < 1e-3);  // stopped, settling on its tyres
    CHECK(std::abs(phase_end_vx[Wheel::RL]) < 1e-6);  // the brakes held it against the torque
    CHECK(phase_end_vx[Wheel::RR] > 0.5);             // until they were released
    CHECK(std::abs(skipping.state.body.vx) < 1e-9);   // the stop on the slope
}

namespace {

bool all_finite(const VehicleState& state) {
    std::array<double, sizeof(VehicleState) / sizeof(double)> values;
    std::memcpy(values.data(), &state, sizeof state);
    return std::ranges::all_of(values, [](double value) { return std::isfinite(value); });
}

}  // namespace

// No NaN, no infinity, no runaway anywhere under random inputs: a property sweep over seeds, each a few seconds of
// inputs that change every 20 to 200 ms to random values over their whole range and beyond it (a pedal past 1, a
// friction of 0, both gears, brakes held and released, steep slopes, the engine's ratio or none). After every step the
// whole state is finite and the car moves no faster than it could have been driven.
TEST(vehicle_random_inputs_keep_every_state_finite) {
    constexpr unsigned kSeeds = 4;
    constexpr int kMs = 2500;

    for (unsigned seed = 1; seed <= kSeeds; seed++) {
        std::mt19937_64 random(seed);
        auto uniform = [&](double low, double high) {
            return std::uniform_real_distribution<double>(low, high)(random);
        };
        auto chance = [&](double p) { return uniform(0, 1) < p; };

        Car car;
        car.init(uniform(0, 250));
        Drive inputs;
        int next_change_ms = 0;
        bool finite = true;
        bool bounded = true;

        for (int ms = 0; ms < kMs && finite; ms++) {
            if (ms == next_change_ms) {
                next_change_ms += static_cast<int>(uniform(20, 200));
                inputs = Drive{};
                inputs.pedal = chance(0.5) ? uniform(0, 1.3) : 0;
                inputs.brake_bar = chance(0.2) ? uniform(0, 250) : -1;
                inputs.throttle = uniform(0, 1);
                inputs.steer_deg = uniform(-540, 540);
                inputs.slope = chance(0.3) ? uniform(-0.4, 0.4) : 0;
                inputs.drive_torque_nm = chance(0.5) ? uniform(-600, 3000) : std::numeric_limits<double>::quiet_NaN();
                inputs.gear_ratio = chance(0.5) ? uniform(3, 16) : 0;
                inputs.reverse = chance(0.15);

                for (Wheel wheel : kWheels) {
                    inputs.mu[wheel] = chance(0.1) ? 0 : uniform(0.05, 1.2);
                    inputs.held[wheel] = chance(0.5);
                    inputs.released[wheel] = chance(0.4);
                }
            }

            car.step(kStepSeconds, inputs);
            finite = all_finite(car.state);

            bounded &= std::hypot(car.state.body.vx, car.state.body.vy) < 100;
        }

        CHECK(finite);
        CHECK(bounded);
    }
}

namespace {

// The car with these inputs until a step ends exactly where it started: from there on the steps are skipped.
Car stand_still(const Drive& inputs) {
    Car car;
    car.init(0);
    VehicleState before;
    int ms = 0;
    do {
        before = car.state;
        car.step(kStepSeconds, inputs);
        ms++;
    } while (ms < 60000 && std::memcmp(&before, &car.state, sizeof before) != 0);

    CHECK(ms < 60000);
    return car;
}

// Whether the standing car, given other inputs, moves on as a car without its memory does, and how fast it gets.
double largest_speed(Car standing, const Drive& changed) {
    bool same = true;
    double largest = 0;
    for (int ms = 0; ms < 300; ms++) {
        Car fresh;
        fresh.state = standing.state;
        fresh.caliper_bar = standing.caliper_bar;
        fresh.step(kStepSeconds, changed);
        standing.step(kStepSeconds, changed);
        same = same && std::memcmp(&standing.state, &fresh.state, sizeof(VehicleState)) == 0;
        largest = std::max(largest, std::abs(standing.state.body.vx));
    }

    CHECK(same);
    return largest;
}

}  // namespace

// Any input that can set a standing car in motion does so, one changed at a time from a standstill whose steps are
// skipped: the slope, the friction, the brakes, the drive torque, the throttle and the direction.
TEST(vehicle_any_changed_input_ends_a_standstill) {
    Drive braked;
    braked.brake_bar = 60;
    braked.slope = 0.1;
    const Car on_a_slope = stand_still(braked);

    Drive changed = braked;
    changed.slope = 0.9;
    CHECK(largest_speed(on_a_slope, changed) > 0.1);
    changed = braked;
    changed.mu = PerWheel<double>::all(0.02);
    CHECK(largest_speed(on_a_slope, changed) > 0.1);
    changed = braked;
    changed.brake_bar = 7;  // 10 bar hold the car
    CHECK(largest_speed(on_a_slope, changed) > 0.01);
    changed = braked;
    changed.drive_torque_nm = 3000;
    CHECK(largest_speed(on_a_slope, changed) > 1e-6);
    changed = braked;
    changed.throttle = 1;
    CHECK(largest_speed(on_a_slope, changed) > 1e-6);

    // forwards the drive helps the brakes hold the slope's pull, backwards it overcomes them
    Drive held = braked;
    held.brake_bar = 25;
    held.drive_torque_nm = 450;
    const Car against_its_drive = stand_still(held);
    changed = held;
    changed.reverse = true;
    CHECK(largest_speed(against_its_drive, changed) > 1e-6);
}

// A step of 1 ms in ten sub-steps is ten steps of 0.1 ms in one.
TEST(vehicle_sub_steps_are_steps) {
    Car whole;
    Car split;
    whole.init(80);
    split.init(80);
    Drive inputs;
    inputs.steer_deg = 60;
    inputs.drive_torque_nm = 800;
    for (int ms = 0; ms < 500; ms++) {
        whole.step(kStepSeconds, inputs, 10);
        split.step(kStepSeconds, inputs, 1, 10);
    }

    CHECK(std::abs(whole.state.body.yaw_rate) > 0.1);
    CHECK(std::abs(whole.state.body.vx - split.state.body.vx) < 1e-9);
    CHECK(std::abs(whole.state.body.vy - split.state.body.vy) < 1e-9);
    CHECK(std::abs(whole.state.body.yaw_rate - split.state.body.yaw_rate) < 1e-9);
}

// A car may also settle bit for bit while it rolls, at the speed where a slope and its drag balance. A brake that
// drags on its turning wheels then stands for its own torque only: more of it slows the car.
TEST(vehicle_more_brake_slows_a_car_at_its_steady_speed) {
    VehicleParams p = e92_m3();
    p.drag_area_m2 = 1000;  // settles within half a minute
    Vehicle vehicle(p);
    vehicle.init(10);
    VehicleInputs in;
    in.drive_torque_nm = 0;
    in.steer_deg = 20;  // (straight ahead the two sides' differences decay without end)
    in.slope = -0.1;
    in.brake_torque_nm = PerWheel<double>::all(20);
    bool settled = false;
    for (int ms = 0; ms < 60000 && !settled; ms++) {
        const VehicleState before = vehicle.state();
        vehicle.step(0.001, in);
        settled = std::memcmp(&before, &vehicle.state(), sizeof before) == 0;
    }
    CHECK(settled);

    const double steady = vehicle.state().body.vx;
    CHECK(steady > 1);
    in.brake_torque_nm = PerWheel<double>::all(100);
    for (int ms = 0; ms < 1000; ms++) {
        vehicle.step(0.001, in);
    }
    CHECK(vehicle.state().body.vx < 0.95 * steady);
}
