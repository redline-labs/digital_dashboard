// Convergence of the integration in the time step.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

#include "mctest/test.h"
#include "rig.h"

using namespace vehicle_dynamics;
using namespace vehicle_dynamics::test;

namespace {

// How far a course stepped at 1 ms may stray from the quarter step's, at worst over the run.
struct Divergence {
    double speed_m_s;  // v_x, v_y
    double yaw_rate;   // rad/s
    double heading;    // rad
    double path_m;
    double wheel_kmh;
};

// What the brakes and the steering do at each millisecond, and the convergence test's tolerances for it.
struct Manoeuvre {
    const char* name;
    double start_kmh;
    PerWheel<double> mu;
    int ms;
    void (*at)(int ms, Drive& inputs);
    Divergence tolerance;
};

// The car at one millisecond: its motion, its path (integrated from its speeds at 1 ms, the same way at every step
// size) and its wheels.
struct Sample {
    double vx, vy, yaw_rate, heading, x, y;
    PerWheel<double> wheel_kmh;
};

// The brakes' pressure is stepped at 1 ms whatever the vehicle's step is, so that only the vehicle's integration
// differs.
std::vector<Sample> run_with_step(const Manoeuvre& manoeuvre, int steps_per_ms, int substeps) {
    Car car;
    car.init(manoeuvre.start_kmh);
    std::vector<Sample> samples;
    Sample path{};

    for (int ms = 0; ms < manoeuvre.ms; ms++) {
        Drive inputs;
        inputs.mu = manoeuvre.mu;
        manoeuvre.at(ms, inputs);
        car.step(kStepSeconds, inputs, substeps, steps_per_ms);

        const BodyState& body = car.state.body;
        path.heading += body.yaw_rate * kStepSeconds;
        path.x += (body.vx * std::cos(path.heading) - body.vy * std::sin(path.heading)) * kStepSeconds;
        path.y += (body.vx * std::sin(path.heading) + body.vy * std::cos(path.heading)) * kStepSeconds;

        Sample sample = path;
        sample.vx = body.vx;
        sample.vy = body.vy;
        sample.yaw_rate = body.yaw_rate;
        for (const Wheel wheel : kWheels) {
            sample.wheel_kmh[wheel] = car.wheel_kmh(wheel);
        }

        samples.push_back(sample);
    }

    return samples;
}

Divergence divergence(const std::vector<Sample>& coarse, const std::vector<Sample>& fine) {
    Divergence worst{};
    for (std::size_t ms = 0; ms < fine.size(); ms++) {
        const Sample& a = coarse[ms];
        const Sample& b = fine[ms];
        worst.speed_m_s = std::max({worst.speed_m_s, std::abs(a.vx - b.vx), std::abs(a.vy - b.vy)});
        worst.yaw_rate = std::max(worst.yaw_rate, std::abs(a.yaw_rate - b.yaw_rate));
        worst.heading = std::max(worst.heading, std::abs(a.heading - b.heading));
        worst.path_m = std::max(worst.path_m, std::hypot(a.x - b.x, a.y - b.y));
        for (const Wheel wheel : kWheels) {
            worst.wheel_kmh = std::max(worst.wheel_kmh, std::abs(a.wheel_kmh[wheel] - b.wheel_kmh[wheel]));
        }
    }

    return worst;
}

const Manoeuvre kManoeuvres[] = {
    {"step steer at 100 km/h, 90 degrees, then lift off",
     100,
     PerWheel<double>::all(1),
     2000,
     [](int ms, Drive& in) {
         in.steer_deg = ms < 200 ? 0 : 90;
         in.drive_torque_nm = ms < 1200 ? 600 : -100;
     },
     {.speed_m_s = 0.0019, .yaw_rate = 2.3e-4, .heading = 8.5e-5, .path_m = 0.0011, .wheel_kmh = 0.0031}},
    {"ABS-like stop on mu 0.5 in a bend",
     80,
     PerWheel<double>::all(0.5),
     2000,
     [](int ms, Drive& in) {
         in.steer_deg = 30;
         in.pedal = ms < 100 ? 0 : 0.8;
         cycle_brakes(ms, in);
     },
     {.speed_m_s = 0.0018, .yaw_rate = 1.2e-4, .heading = 1e-4, .path_m = 3.7e-4, .wheel_kmh = 0.077}},
    {"launch with wheelspin on split mu",
     10,
     PerWheel<double>{{1, 0.3, 1, 0.3}},
     1500,
     [](int, Drive& in) {
         in.drive_torque_nm = 2400;
         in.gear_ratio = 4.055 * 3.846;
         in.steer_deg = 10;
     },
     {.speed_m_s = 3.6e-5, .yaw_rate = 1.1e-5, .heading = 1.05e-6, .path_m = 3.9e-5, .wheel_kmh = 0.002}},
    {"all four wheels locked, sliding 5 s down a 25 % slope on mu 0.3",
     60,
     PerWheel<double>::all(0.3),
     5000,
     [](int ms, Drive& in) {
         in.slope = -0.25;
         in.pedal = ms < 100 ? 0 : 0.8;
     },
     {.speed_m_s = 6e-6, .yaw_rate = 1e-9, .heading = 1e-9, .path_m = 1e-4, .wheel_kmh = 0.001}},
    {"ABS-like stop from 120 km/h on split mu 0.1 / 1, steering to -60 degrees",
     120,
     PerWheel<double>{{0.1, 1, 0.1, 1}},
     4000,
     [](int ms, Drive& in) {
         in.steer_deg = ms < 500 ? -0.12 * ms : -60;
         in.pedal = ms < 100 ? 0 : 0.55;
         cycle_brakes(ms, in);
     },
     {.speed_m_s = 0.0063, .yaw_rate = 3.1e-4, .heading = 1.4e-4, .path_m = 0.0128, .wheel_kmh = 0.052}},
    {"ABS-like stop from 100 km/h on ice, mu 0.1",
     100,
     PerWheel<double>::all(0.1),
     4000,
     [](int ms, Drive& in) {
         in.pedal = ms < 100 ? 0 : 0.6;
         cycle_brakes(ms, in);
     },
     {.speed_m_s = 2.9e-4, .yaw_rate = 5e-6, .heading = 1.1e-5, .path_m = 5.1e-5, .wheel_kmh = 0.0044}},
    // (the car comes to rest on its tyres' carcasses, with nothing captured, and springs back on them by about 3 mm)
    {"ABS-like stop from 30 km/h on mu 1 to rest",
     30,
     PerWheel<double>::all(1),
     3000,
     [](int ms, Drive& in) {
         in.pedal = ms < 100 ? 0 : 0.8;
         cycle_brakes(ms, in);
     },
     {.speed_m_s = 0.0018, .yaw_rate = 5.5e-4, .heading = 1.4e-4, .path_m = 5.5e-4, .wheel_kmh = 0.31}},
    // (the lateral model at its lowest speeds, where the side forces are the carcasses' springs and their damping)
    {"a crawl at full lock braked to rest from 7 km/h on mu 1",
     7,
     PerWheel<double>::all(1),
     2000,
     [](int ms, Drive& in) {
         in.steer_deg = 450;
         in.pedal = ms < 300 ? 0 : 0.05;
     },
     {.speed_m_s = 1.9e-4, .yaw_rate = 1.3e-4, .heading = 2.55e-5, .path_m = 7.2e-5, .wheel_kmh = 0.0152}},
};

}  // namespace

// Convergence in the time step: the same manoeuvres stepped at 1 ms and at a quarter of it follow the same course,
// compared at every millisecond. The integration is first order (explicit wheels and body): halving the step halves the
// difference, and the 1 ms course's own error is about 4/3 of its difference from the quarter step's. Each
// tolerance is about 1.25 times what the vehicle gives, so that an integration made coarser (7 sub-steps, whose
// differences are 1.4 to 1.6 times as large) fails: loosen one only with the reason. It is 2.5 times for the stop to
// rest, whose end, a wheel that stops and the car's spring-back, falls a fraction of a millisecond apart, and twice for
// the locked wheels, whose differences are next to nothing.
TEST(vehicle_time_step_convergence) {
    for (const Manoeuvre& manoeuvre : kManoeuvres) {
        const std::vector<Sample> fine = run_with_step(manoeuvre, 4, Vehicle::kSubstepsPerMillisecond);
        const Divergence worst = divergence(run_with_step(manoeuvre, 1, Vehicle::kSubstepsPerMillisecond), fine);
        const Divergence& tolerance = manoeuvre.tolerance;
        CHECK(worst.speed_m_s < tolerance.speed_m_s);
        CHECK(worst.yaw_rate < tolerance.yaw_rate);
        CHECK(worst.heading < tolerance.heading);
        CHECK(worst.path_m < tolerance.path_m);
        CHECK(worst.wheel_kmh < tolerance.wheel_kmh);
    }
}
