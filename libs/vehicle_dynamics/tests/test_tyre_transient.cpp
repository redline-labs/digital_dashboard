// The tyre's transient behaviour (transient_tyre): Pacejka's single contact point model, whose
// relaxation length is the force curve's local slope over the carcass's stiffness. Checked on the default front tyre
// (the Continental SportContact 5, derived 245/35 R19) at the dataset's own friction and measurement speed, against
// expectations made here without the transient code: the relaxation lengths at zero slip from the published PTX/PTY
// formulas, the carcass's stiffness from them and the published slip stiffness, the steady-state forces from the
// Magic Formula (tested on its own in test_tyre.cpp), and the model's defining equation, dF/dx = C (s - s'),
// integrated in the force on a fine grid.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include "mctest/test.h"
#include "vehicle_dynamics/constants.h"
#include "vehicle_dynamics/magic_formula.h"
#include "vehicle_dynamics/tyre_catalogue.h"
#include "vehicle_dynamics/tyre_transient.h"

using namespace vehicle_dynamics;

namespace {

constexpr double kLoadN = 4000;

const TyreCoefficients& front_tyre() {
    return *continental_sc5_19().front;
}

// On the dataset's own surface at its measurement speed, upright, no axle compliance, on the side it was measured as:
// where the measured relaxation lengths and stiffnesses hold as published.
TyreConditions conditions() {
    const TyreCoefficients& t = front_tyre();
    return {.load_n = kLoadN, .speed_m_s = t.longvl, .fitted_on = t.measured_as};
}

// The relaxation lengths at zero slip by MF's formulas (PTX2, PTX3 0 in this set; upright; LFZO, LSGKP, LSGAL 1).
double sigma_kappa0() {
    const TyreCoefficients& t = front_tyre();
    return kLoadN * t.ptx1 * t.unloaded_radius / t.fnomin;
}

double sigma_alpha0() {
    const TyreCoefficients& t = front_tyre();
    return t.pty1 * std::sin(2 * std::atan(kLoadN / (t.pty2 * t.fnomin))) * t.unloaded_radius;
}

// The slip stiffness at zero slip by MF's formula (LKX 1): with the measured length it fixes the carcass's stiffness.
double slip_stiffness0() {
    const TyreCoefficients& t = front_tyre();
    const double dfz = (kLoadN - t.fnomin) / t.fnomin;
    return kLoadN * (t.pkx1 + t.pkx2 * dfz) * std::exp(t.pkx3 * dfz);
}

double steady_fx(double kappa) {
    return magic_formula(front_tyre(), kappa, 0, conditions()).longitudinal_n;
}

// The tyre rolled `rolled_m` at the conditions' speed with the wheel at these slips (its slip velocities the slips
// times the speed).
TyreForce roll(TransientSlips& contact, double kappa, double tan_alpha, double rolled_m) {
    const double speed = conditions().speed_m_s;
    const WheelSlipVelocities wheel{
        .longitudinal_m_s = kappa * speed, .lateral_m_s = tan_alpha * speed, .rolling_m_s = speed};
    return transient_tyre(front_tyre(), contact, wheel, rolled_m / speed, conditions(), 1).force;
}

// A contact point at these slips, its relaxation lengths taken there (a step of no distance).
TransientSlips contact_at(double kappa, double tan_alpha) {
    TransientSlips contact{.kappa = kappa, .tan_alpha = tan_alpha};
    roll(contact, kappa, tan_alpha, 0);
    return contact;
}

}  // namespace

// The model's inputs as published: the property file's relaxation lengths, and no others.
TEST(tyre_transient_lengths_at_zero_slip_are_the_measured_ones) {
    const TyreCoefficients& t = front_tyre();
    CHECK_EQ(t.ptx2, 0.0);
    CHECK_EQ(t.ptx3, 0.0);
    const TransientSlips contact = contact_at(0, 0);
    // (the zero-slip forces' shifts move the slopes' point a little off the curves' straight middle)
    CHECK(std::abs(contact.relaxation.longitudinal_m / sigma_kappa0() - 1) < 0.01);
    CHECK(std::abs(contact.relaxation.lateral_m / sigma_alpha0() - 1) < 0.01);
    CHECK(sigma_kappa0() > 0.3 && sigma_kappa0() < 0.5);  // 0.40 m
    CHECK(sigma_alpha0() > 0.4 && sigma_alpha0() < 0.6);  // 0.53 m
}

// A step of a small slip (well within the linear range): the force follows it as a first-order lag in the distance
// rolled, F(x) = F0 + (F_ss - F0) (1 - exp(-x / sigma0)), sigma0 the measured length, in each direction alone.
TEST(tyre_transient_step_follows_the_first_order_lag_at_small_slip) {
    constexpr double kStep = 0.002;
    constexpr double kRolledM = 0.0005;  // 0.5 mm a step: 1 ms at 0.5 m/s, a sub-step at 10 m/s

    struct Direction {
        double kappa, tan_alpha;
        double sigma0;
        bool lateral;
    };
    for (const Direction& d : {Direction{kStep, 0, sigma_kappa0(), false}, Direction{0, kStep, sigma_alpha0(), true}}) {
        TransientSlips contact = contact_at(0, 0);
        auto force_of = [&](const TyreForce& f) { return d.lateral ? f.lateral_n : f.longitudinal_n; };
        const double before = force_of(magic_formula(front_tyre(), 0, 0, conditions()));
        const double after = force_of(magic_formula(front_tyre(), d.kappa, -std::atan(d.tan_alpha), conditions()));
        CHECK(std::abs(after - before) > 100);  // N: a step the forces resolve

        double worst = 0;
        for (int step = 1; step <= static_cast<int>(3 * d.sigma0 / kRolledM); step++) {
            const double force = force_of(roll(contact, d.kappa, d.tan_alpha, kRolledM));
            const double expected = before + (after - before) * (1 - std::exp(-step * kRolledM / d.sigma0));
            worst = std::max(worst, std::abs(force - expected) / std::abs(after - before));
        }

        CHECK(worst < 0.01);  // of the step
    }
}

// A tyre at its braking peak whose wheel's slip falls back into the linear range (an ABS release): the force follows
// the model's own equation dF/dx = C (s - s'(F)), C = K0 / sigma0 the carcass's stiffness, here integrated in the
// force (s'(F) the steady curve's inverse on its rising branch, by bisection) on a 0.1 mm grid. Near the peak the
// relaxation length, the slope over C, is short, and the force comes back as fast as the carcass unwinds: half its
// fall within 0.2 m, where one constant length sigma0 (the contact slip lagging at 0.40 m) took 0.5 m; the last of
// it, back in the linear range, at the full length. The model trails the reference by about a centimetre, the floor
// of its length at the peak (5 cm).
TEST(tyre_transient_saturated_tyre_regains_grip_over_the_shortened_length) {
    constexpr double kGridM = 1e-4;
    constexpr double kWheelSlip = -0.01;
    const double carcass_n_per_m = slip_stiffness0() / sigma_kappa0();

    // the braking peak: the slip at the force's least on a fine grid
    double peak_slip = 0;
    for (double kappa = 0; kappa > -0.4; kappa -= 1e-5) {
        peak_slip = steady_fx(kappa) < steady_fx(peak_slip) ? kappa : peak_slip;
    }

    const double peak_force = steady_fx(peak_slip);
    const double half_force = (peak_force + steady_fx(kWheelSlip)) / 2;
    CHECK(peak_slip < -0.05 && peak_slip > -0.2);
    auto inverse = [&](double force) {  // on the rising branch, between the peak and 0
        double low = peak_slip, high = 0.0;
        for (int i = 0; i < 60; i++) {
            const double mid = (low + high) / 2;
            (steady_fx(mid) < force ? low : high) = mid;
        }

        return (low + high) / 2;
    };

    TransientSlips contact = contact_at(peak_slip, 0);
    double reference = peak_force;
    double worst = 0;
    double model_half_m = 0;  // where each has come back half the way
    double reference_half_m = 0;
    for (int step = 1; step <= 5000; step++) {
        // the reference, by Heun's method in the force
        const double rate = carcass_n_per_m * (kWheelSlip - inverse(reference));
        const double predicted = reference + rate * kGridM;
        reference += (rate + carcass_n_per_m * (kWheelSlip - inverse(predicted))) / 2 * kGridM;

        const double force = roll(contact, kWheelSlip, 0, kGridM).longitudinal_n;
        worst = std::max(worst, std::abs(force - reference));
        model_half_m = model_half_m == 0 && force >= half_force ? step * kGridM : model_half_m;
        reference_half_m = reference_half_m == 0 && reference >= half_force ? step * kGridM : reference_half_m;
    }

    // one constant length: the contact slip, lagging from the peak's to the wheel's, reaches the half force's slip at
    const double constant_half_m =
        sigma_kappa0() * std::log((peak_slip - kWheelSlip) / (inverse(half_force) - kWheelSlip));
    CHECK(worst < 0.04 * std::abs(peak_force));
    CHECK(reference_half_m > 0.1 && reference_half_m < 0.25);
    CHECK(model_half_m > 0 && std::abs(model_half_m - reference_half_m) < 0.02);
    CHECK(model_half_m < 0.5 * constant_half_m);
}

// Past the peak the contact patch slides and its force follows the wheel's slip within the floor's few centimetres;
// a locked tyre's contact slip is the wheel's, and a tyre sliding sideways at 30 degrees likewise.
TEST(tyre_transient_sliding_tyre_follows_its_slip_at_once) {
    TransientSlips contact = contact_at(-0.02, 0.02);
    for (int step = 0; step < 2500; step++) {  // 0.5 m: ten of the floor lengths
        roll(contact, -1, std::tan(30 * std::numbers::pi / 180), 0.0002);
    }

    CHECK(std::abs(contact.kappa + 1) < 0.01);
    CHECK(std::abs(contact.tan_alpha - std::tan(30 * std::numbers::pi / 180)) < 0.01);
    CHECK(contact.relaxation.longitudinal_m < 0.06);
    CHECK(contact.relaxation.lateral_m < 0.06);
}

// A sliding patch whose slip velocity turns against its sliding sticks again where it is: its carcass's deflection, the
// force it carries over its stiffness in each direction (F = C u), goes on unbroken, so both components of the
// carcass's force, and the elastic energy F^2 / 2C, are the same just after the change as just before. Over the
// slides of a locked or sliding front tyre on the test surface, the dry road and ice (mu 0.9 and 0.15 at the road
// friction 0.8), mounted on either side, braked to rest on its wheel's lock or sliding sideways, with the
// slip velocity reversed for a step too short to move the slips (1 ns). The restart is on the rising part of the curve
// (its relaxation lengths above the sliding floor's 5 cm). Slips only scaled down to the sliding force's
// magnitude turn the force: a front tyre braked to rest gains 1.2 kN of side force in a sub-step.
TEST(tyre_transient_a_sliding_patch_sticks_again_with_the_force_it_carries) {
    const TyreCoefficients& t = front_tyre();
    int stuck = 0;
    for (const double friction : {1.0, 0.72, 0.12}) {
        for (const TyreSide side : {TyreSide::kLeft, TyreSide::kRight}) {
            for (const auto& [kappa, tan_alpha] : {std::pair{-0.96, 0.14}, std::pair{-1.0, 0.0}, std::pair{-0.5, -0.3},
                                                   std::pair{-0.3, 0.6}, std::pair{-0.05, 1.0}, std::pair{0.4, -0.2}}) {
                TyreConditions at = conditions();
                at.load_n = 5400;
                at.friction = friction;
                at.speed_m_s = 0;
                at.cornering_stiffness_scale = 0.8241;
                at.fitted_on = side;
                TransientSlips contact{.kappa = kappa, .tan_alpha = tan_alpha};
                transient_tyre(t, contact, WheelSlipVelocities{.longitudinal_m_s = kappa, .lateral_m_s = tan_alpha}, 0,
                               at, 1);
                if (!(contact.relaxation.longitudinal_m <= 0.05 || contact.relaxation.lateral_m <= 0.05)) {
                    continue;  // not sliding
                }

                const TyreForce sliding = magic_formula(t, contact.kappa, -std::atan(contact.tan_alpha), at);
                const WheelSlipVelocities against{.longitudinal_m_s = -0.01 * contact.kappa,
                                                  .lateral_m_s = -0.01 * contact.tan_alpha};
                const TyreForce after = transient_tyre(t, contact, against, 1e-9, at, 1).carcass;
                const double tolerance_n = 1e-4 * std::hypot(sliding.longitudinal_n, sliding.lateral_n) + 0.01;
                CHECK(std::abs(after.longitudinal_n - sliding.longitudinal_n) < tolerance_n);
                CHECK(std::abs(after.lateral_n - sliding.lateral_n) < tolerance_n);
                CHECK(contact.relaxation.longitudinal_m > 0.05 && contact.relaxation.lateral_m > 0.05);
                stuck++;
            }
        }
    }

    CHECK(stuck >= 24);
}

// A gripping patch steps its carcass's force, C (V_s - |V| s') h per direction, and takes the slips that give it (the
// generalised relaxation lengths' whole matrix, Romano et al. 2023). At the longitudinal peak, where the slope and the
// diagonal length with it vanish (the length at its floor), a tyre rocking back on a locked wheel unwinds at the
// spring's rate: were its slips stepped over the floor's length it would barely unwind, and push the car back with its
// full force while its F^2 / 2C hardly fell (up to 0.93 J from nothing in a millisecond of a stop on ice). A side
// force whose slip velocity holds it stays as the longitudinal slip moves under it, where the combined-slip weights at
// the slips held would raise it.
TEST(tyre_transient_a_gripping_patch_steps_its_force_at_the_carcass_spring_rate) {
    const TyreCoefficients& t = front_tyre();
    const TyreConditions at = conditions();
    const CarcassStiffness c = carcass_stiffness(t, at);
    constexpr double kH = 1e-4;

    double peak = 0.01;
    for (double kappa = 0.01; kappa < 0.5; kappa += 1e-4) {
        peak = steady_fx(kappa) > steady_fx(peak) ? kappa : peak;
    }
    TransientSlips at_peak = contact_at(peak, 0);
    CHECK(at_peak.relaxation.longitudinal_m <= kMinRelaxationLength);
    const double peak_n = at_peak.carried->longitudinal_n;
    const WheelSlipVelocities rocking{.longitudinal_m_s = -0.2, .rolling_m_s = 0.1};
    const double spring_n = c.longitudinal_n_per_m * (rocking.longitudinal_m_s - rocking.rolling_m_s * peak) * kH;
    const TyreForce unwound = transient_tyre(t, at_peak, rocking, kH, at, 1).carcass;
    CHECK(std::abs(unwound.longitudinal_n - peak_n - spring_n) < 0.01 * -spring_n);

    const double speed = at.speed_m_s;
    TransientSlips combined = contact_at(0.03, 0.02);
    CHECK(combined.relaxation.longitudinal_m > kMinRelaxationLength);
    CHECK(combined.relaxation.lateral_m > kMinRelaxationLength);
    const TyreForce held = *combined.carried;
    const TyreForce after =
        transient_tyre(t, combined, {.longitudinal_m_s = 0, .lateral_m_s = 0.02 * speed, .rolling_m_s = speed}, kH, at,
                       1)
            .carcass;
    CHECK(after.longitudinal_n < held.longitudinal_n - 1);
    CHECK(std::abs(after.lateral_n - held.lateral_n) < 1e-6 * std::abs(held.lateral_n));
    CHECK(std::abs(magic_formula(t, combined.kappa, -std::atan(0.02), at).lateral_n - held.lateral_n) > 0.1);
}

// The force a patch sticks again with is the one its carcass carried, not the sliding force at a load that changed
// since: a car at rest on locked, wound-up tyres rocks its loads by tens of newtons a tick, and a patch that stuck at
// each new load's sliding force would raise its carcass's deflection with every rise and never give it back (0.52 J
// from nothing in a millisecond). A load 5 % up holds the force; a load 60 % down, whose peak is below
// the carried force, slides within that peak.
TEST(tyre_transient_a_patch_sticks_again_with_the_force_carried_across_a_load_change) {
    const TyreCoefficients& t = front_tyre();
    TyreConditions at = conditions();
    at.load_n = 5000;
    at.speed_m_s = 0;
    TransientSlips contact{.kappa = -0.9, .tan_alpha = 0.05};
    transient_tyre(t, contact, WheelSlipVelocities{.longitudinal_m_s = -0.9, .lateral_m_s = 0.05}, 0, at, 1);
    CHECK(contact.relaxation.longitudinal_m <= 0.05);
    const TyreForce carried = *contact.carried;

    TransientSlips up = contact;
    TyreConditions heavier = at;
    heavier.load_n = 5250;
    const WheelSlipVelocities against{.longitudinal_m_s = 0.01, .lateral_m_s = -0.0005};
    const TyreForce held = transient_tyre(t, up, against, 1e-9, heavier, 1).carcass;
    const double sliding_heavier_n =
        magic_formula(t, contact.kappa, -std::atan(contact.tan_alpha), heavier).longitudinal_n;
    CHECK(std::abs(sliding_heavier_n) > std::abs(carried.longitudinal_n) * 1.03);
    CHECK(std::abs(held.longitudinal_n - carried.longitudinal_n) < 1e-4 * std::abs(carried.longitudinal_n) + 0.01);
    CHECK(std::abs(held.lateral_n - carried.lateral_n) < 1e-4 * std::abs(carried.longitudinal_n) + 0.01);

    TransientSlips down = contact;
    TyreConditions lighter = at;
    lighter.load_n = 2000;
    const double peak_n = peak_longitudinal_force(t, lighter);
    CHECK(peak_n < std::abs(carried.longitudinal_n));
    const TyreForce slid = transient_tyre(t, down, against, 1e-9, lighter, 1).carcass;
    CHECK(std::hypot(slid.longitudinal_n, slid.lateral_n) <= peak_n * 1.001);
}

// The deflection is the state, F = C u (Pacejka, 3rd ed., 7.2.3): across a change of the load or the friction the
// contact slips move so that the formula gives the force the carcass carried, both components, on the rising part
// (near the peak too, where the force at the same slips goes with mu F_z); with no change the slips stay to the bit. A
// lighter tyre whose peak no longer carries the force slides at its friction. A locked wheel's patch sliding under a
// load 5 % up gains what its slide winds in over the sub-step, C |V_s| h (0.6 N at 3 cm/s, 97 N at 5 m/s, 100 us),
// while that is below the friction's rise; at 20 m/s it follows its friction.
TEST(tyre_transient_a_change_of_load_or_friction_holds_the_carcass_force) {
    const TyreCoefficients& t = front_tyre();
    const TyreConditions from = conditions();
    const WheelSlipVelocities still{};
    int held = 0;
    for (const auto& [kappa, tan_alpha] : {std::pair{-0.02, 0.01}, std::pair{-0.06, 0.03}, std::pair{0.04, -0.02}}) {
        for (const auto& [load_n, friction] :
             {std::pair{4400.0, 1.0}, std::pair{3600.0, 1.0}, std::pair{4000.0, 1.1}}) {
            TransientSlips contact = contact_at(kappa, tan_alpha);
            const TyreForce carried = magic_formula(t, kappa, -std::atan(tan_alpha), from);
            contact.carried = carried;
            TyreConditions to = from;
            to.load_n = load_n;
            to.friction = friction;
            hold_carried_force(t, to, contact, still, 1e-4, 1);
            const TyreForce now = magic_formula(t, contact.kappa, -std::atan(contact.tan_alpha), to);
            if (std::hypot(carried.longitudinal_n, carried.lateral_n) > peak_longitudinal_force(t, to)) {
                // (past what the lighter tyre's peak carries: it slides at its friction, the force falls)
                CHECK(contact.kappa == kappa && contact.tan_alpha == tan_alpha);
                CHECK(std::hypot(now.longitudinal_n, now.lateral_n) <
                      std::hypot(carried.longitudinal_n, carried.lateral_n));
                continue;
            }

            CHECK(std::abs(now.longitudinal_n - carried.longitudinal_n) < 1e-6);
            CHECK(std::abs(now.lateral_n - carried.lateral_n) < 1e-6);
            held++;
        }
    }

    CHECK_EQ(held, 8);

    TransientSlips same = contact_at(-0.02, 0.01);
    same.carried = magic_formula(t, same.kappa, -std::atan(same.tan_alpha), from);
    const TransientSlips before = same;
    hold_carried_force(t, from, same, still, 1e-4, 1);
    CHECK(same.kappa == before.kappa && same.tan_alpha == before.tan_alpha);

    // a locked wheel's sliding patch, under a load 5 % up
    TyreConditions rest = from;
    rest.speed_m_s = 0;
    for (const double slide_m_s : {0.03, 5.0, 20.0}) {
        TransientSlips sliding{.kappa = -0.9, .tan_alpha = 0.05};
        transient_tyre(t, sliding, WheelSlipVelocities{.longitudinal_m_s = -0.9, .lateral_m_s = 0.05}, 0, rest, 1);
        CHECK(sliding.relaxation.longitudinal_m <= 0.05);
        const TyreForce carried = *sliding.carried;
        TyreConditions heavier = rest;
        heavier.load_n = 1.05 * rest.load_n;
        const WheelSlipVelocities slide{.longitudinal_m_s = -slide_m_s};
        const double h = 1e-4;
        hold_carried_force(t, heavier, sliding, slide, h, 1);
        const TyreForce now = magic_formula(t, sliding.kappa, -std::atan(sliding.tan_alpha), heavier);
        const double rise_n =
            std::hypot(now.longitudinal_n, now.lateral_n) - std::hypot(carried.longitudinal_n, carried.lateral_n);
        const CarcassStiffness c = carcass_stiffness(t, heavier);
        const double winding_n = std::min(c.longitudinal_n_per_m, c.lateral_n_per_m) * slide_m_s * h;
        const double friction_rise_n = std::hypot(carried.longitudinal_n, carried.lateral_n) * 0.04;
        if (winding_n < friction_rise_n) {
            CHECK(std::abs(rise_n - winding_n) < 1e-3);       // the slide's winding
            CHECK(sliding.relaxation.longitudinal_m > 0.05);  // gripping
        } else {
            CHECK(sliding.kappa == -0.9 || std::abs(sliding.kappa + 0.9) < 0.05);  // sliding on: its friction's
            CHECK(rise_n > friction_rise_n);
        }
    }
}

// The carcass's deflection is the state (u = sigma s' in the linear range): a load that steps between two sub-steps
// leaves the deflection, and so the carcass's elastic energy F^2 / 2C per direction, about where it was: within 10 %
// for load steps of -20 to +20 % on dry and wet roads (within 4 % for 10 %; the stiffness over the measured length
// varies a little with the load), where at the contact slip itself the energy goes with the load's square or so; a
// sliding direction keeps its slip.
TEST(tyre_transient_a_load_step_keeps_the_carcass_deflection) {
    const TyreCoefficients& t = front_tyre();
    auto energy = [&](const TransientSlips& contact, const TyreConditions& at) {
        const TyreForce f = magic_formula(t, contact.kappa, -std::atan(contact.tan_alpha), at);
        const CarcassStiffness c = carcass_stiffness(t, at);
        return std::pair{f.longitudinal_n * f.longitudinal_n / (2 * c.longitudinal_n_per_m),
                         f.lateral_n * f.lateral_n / (2 * c.lateral_n_per_m)};
    };
    for (const double friction : {1.0, 0.5}) {
        for (const double to_n : {3200.0, 3600.0, 4400.0, 4800.0}) {
            TyreConditions from = conditions();
            from.friction = friction;
            TyreConditions to = from;
            to.load_n = to_n;
            TransientSlips contact = contact_at(-0.01, 0.01);
            contact.relaxation = {.longitudinal_m = 0.3, .lateral_m = 0.4};
            const auto before = energy(contact, from);
            carry_deflection(t, contact, from.load_n, to.load_n, 0);
            const auto after = energy(contact, to);
            CHECK(std::abs(after.first / before.first - 1) < 0.1);
            CHECK(std::abs(after.second / before.second - 1) < 0.1);
        }
    }

    TransientSlips sliding{.kappa = -0.9, .tan_alpha = 0.3, .relaxation = {.longitudinal_m = 0.05, .lateral_m = 0.05}};
    carry_deflection(t, sliding, 4000, 4800, 0);
    CHECK(sliding.kappa == -0.9 && sliding.tan_alpha == 0.3);
}

// At rest the carcass is a spring (Pacejka, 3rd ed., chapter 7: the deflection takes the slip velocity, F = C u): a
// wheel whose tread moves over the road at 1 mm/s for 1 ms deflects its carcass by 1 micrometre, and its force grows by
// C times that, C = K0 / sigma0 from the published slip stiffness and relaxation length; with no slip velocity the
// deflection and its force hold, step after step, to the bit.
TEST(tyre_transient_carcass_at_rest_is_a_spring_that_holds) {
    const TyreCoefficients& t = front_tyre();
    TyreConditions at = conditions();
    at.speed_m_s = 0;
    TransientSlips contact = contact_at(-0.002, 0);
    const double carcass_n_per_m = slip_stiffness0() / sigma_kappa0();
    const TyreForce before = transient_tyre(t, contact, WheelSlipVelocities{}, 1e-4, at, 1).carcass;
    TransientSlips pushed = contact;
    double after = 0;
    for (int step = 0; step < 10; step++) {
        after = transient_tyre(t, pushed, WheelSlipVelocities{.longitudinal_m_s = 1e-3}, 1e-4, at, 1)
                    .carcass.longitudinal_n;
    }

    // (the slope at the contact slip is within 1 % of the zero-slip stiffness there)
    CHECK(std::abs((after - before.longitudinal_n) / (carcass_n_per_m * 1e-6) - 1) < 0.02);

    TransientSlips held = contact;
    for (int step = 0; step < 1000; step++) {
        const TyreForce force = transient_tyre(t, held, WheelSlipVelocities{}, 1e-4, at, 1).force;
        CHECK(force.longitudinal_n == before.longitudinal_n && force.lateral_n == before.lateral_n);
    }
}

// Below VXLOW MF's low-speed damping acts as a damper in parallel with the carcass: at small slips the force is the
// carcass's plus k V_s times MF-Tyre's fade 1/2 (1 + cos(pi V / VXLOW)), k = 2 sqrt(C F_z / g) (the carcass's spring
// with the tyre's share of the car's mass critically damped; C = K0 / sigma0 from the published formulas): all of it
// at rest, half at VXLOW / 2, none from VXLOW up.
TEST(tyre_transient_low_speed_damping_is_a_damper_faded_out_at_vxlow) {
    const TyreCoefficients& t = front_tyre();
    CHECK_EQ(t.vxlow, 1.0);
    const double damping_n_s_per_m = 2 * std::sqrt(slip_stiffness0() / sigma_kappa0() * kLoadN / kStandardGravity);
    CHECK(damping_n_s_per_m > 15e3 && damping_n_s_per_m < 30e3);
    constexpr double kSlipVelocity = 2e-3;  // m/s: well within the linear range

    for (const auto& [speed, share] : {std::pair{0.0, 1.0}, std::pair{0.5, 0.5}, std::pair{1.0, 0.0}}) {
        TyreConditions at = conditions();
        at.speed_m_s = speed;
        TransientSlips contact = contact_at(-0.002, 0);
        // (a step of no time: the contact slips stay where they are)
        const TransientForce force = transient_tyre(
            t, contact, WheelSlipVelocities{.longitudinal_m_s = kSlipVelocity, .rolling_m_s = speed}, 0, at, 1);
        const double damper_n = force.force.longitudinal_n - force.carcass.longitudinal_n;
        CHECK(std::abs(damper_n - share * damping_n_s_per_m * kSlipVelocity) <
              0.01 * damping_n_s_per_m * kSlipVelocity);
    }
}

// The tyre's share of the car's mass on its carcass, released at rest from a braking deflection with its wheel held
// (the slip velocity the mass's own, negated): the damping is critical, so the mass comes back to the undeflected
// carcass without overshooting it: the carcass's force (its deflection) never turns the other way and the mass never
// turns back, and within two periods of the undamped spring (2 pi sqrt(m / C), about 0.24 s each) the deflection is
// below a hundredth of its start ((1 + omega t) exp(-omega t) at omega t = 4 pi: 7e-4). The force on the mass, the
// carcass's and the damper's, does turn: the damper brakes the returning mass.
TEST(tyre_transient_carcass_at_rest_settles_without_overshoot) {
    const TyreCoefficients& t = front_tyre();
    const double mass_kg = kLoadN / kStandardGravity;
    TransientSlips contact = contact_at(-0.02, 0);
    double speed = 0;
    double start_n = 0;
    double most_n = -1e9;  // the carcass's force, the most positive
    double fastest_forward = 0;
    double last_n = 0;
    constexpr double kH = 1e-4;
    const double period_s = 2 * std::numbers::pi * std::sqrt(mass_kg / (slip_stiffness0() / sigma_kappa0()));
    for (int step = 0; step * kH < 2 * period_s; step++) {
        TyreConditions at = conditions();
        at.speed_m_s = speed;
        const TransientForce force = transient_tyre(
            t, contact, WheelSlipVelocities{.longitudinal_m_s = -speed, .rolling_m_s = std::abs(speed)}, kH, at, 1);
        start_n = step == 0 ? force.carcass.longitudinal_n : start_n;
        most_n = std::max(most_n, force.carcass.longitudinal_n);
        last_n = force.carcass.longitudinal_n;
        speed += force.force.longitudinal_n / mass_kg * kH;
        fastest_forward = std::max(fastest_forward, speed);
    }

    CHECK(start_n < -2000);
    CHECK(most_n <= 0);
    CHECK(fastest_forward == 0);
    CHECK(std::abs(last_n) < 0.01 * -start_n);
}

// A wheel spinning at 2 m/s while its car crawls at 5 cm/s (its slip 40): the contact point's slip runs to the property
// file's KPUMAX (1.5), not past it, and the force is the formula's there. (Its lateral slip leaves 0 by 1.3e-3 while
// the patch still grips: the carcass holds its side force, the zero-slip one, as the longitudinal slip rises under it.)
TEST(tyre_transient_spinning_wheel_at_walking_pace_stays_within_the_valid_range) {
    const TyreCoefficients& t = front_tyre();
    TyreConditions at = conditions();
    at.speed_m_s = 0.05;
    TransientSlips
        contact;  // (at rest at these conditions: contact_at's are another speed's, whose force it would hold)
    double force = 0;
    for (int step = 0; step < 2000; step++) {  // 0.1 s
        force = transient_tyre(t, contact, WheelSlipVelocities{.longitudinal_m_s = 2, .rolling_m_s = 0.05}, 5e-5, at, 1)
                    .force.longitudinal_n;
    }

    CHECK_EQ(t.kpumax, 1.5);
    CHECK_EQ(contact.kappa, 1.5);
    CHECK(std::abs(contact.tan_alpha) < 0.01);
    CHECK(std::abs(force - magic_formula(t, 1.5, -std::atan(contact.tan_alpha), at).longitudinal_n) < 1e-6);
}

// The formula takes its slips within the property file's valid ranges, as MF-Tyre does (KPUMIN..KPUMAX ±1.5 for the
// Continental): past them a fitted term has no data behind it. The kappa-induced side force (RVY1 -1280, RVY6 -3e-7:
// linear in kappa) would take a wheel spinning at kappa 41 on mu 0.02 to three times its peak side force; within the
// range, and at the raw kappa (not scaled to the test surface's like the combined-slip weights), no slip, slip angle or
// road takes the tyre past the measured excess of its friction ellipse.
TEST(tyre_slips_are_limited_to_the_valid_range) {
    const TyreCoefficients& t = *find_tyre("conti-sc5-255-35r19")->coefficients;
    CHECK_EQ(t.kpumin, -1.5);
    CHECK_EQ(t.kpumax, 1.5);
    const TyreConditions dry{.load_n = 3500, .speed_m_s = 0.5, .fitted_on = t.measured_as};
    for (double kappa : {8.0, 41.0, -8.0}) {
        const double limit = kappa > 0 ? t.kpumax : t.kpumin;
        const TyreForce far = magic_formula(t, kappa, 0.3, dry);
        const TyreForce at_limit = magic_formula(t, limit, 0.3, dry);
        CHECK(far.longitudinal_n == at_limit.longitudinal_n && far.lateral_n == at_limit.lateral_n);
    }

    double worst = 0;
    for (double friction : {1.0, 0.3, 0.07, 0.025}) {
        const TyreConditions at{.load_n = 3500, .friction = friction, .speed_m_s = 0.5, .fitted_on = t.measured_as};
        const double peak_x = peak_longitudinal_force(t, at);
        const double peak_y = peak_lateral_force(t, at);
        for (double kappa : {-41.0, -1.0, -0.2, 0.2, 1.0, 8.0, 41.0}) {
            for (double alpha_deg : {2.0, 10.0, 30.0, 60.0, 85.0}) {
                const TyreForce force = magic_formula(t, kappa, alpha_deg * std::numbers::pi / 180, at);
                worst = std::max(worst, std::hypot(force.longitudinal_n / peak_x, force.lateral_n / peak_y));
            }
        }
    }

    CHECK(worst < 1.06);  // the measured tyre's own excess on its test surface, up to 5.3 % (tyre_ellipse_allowance)
}

// The measured lengths' change with the load: sigma = F_z (PTX1 + PTX2 dfz) exp(-PTX3 dfz) R0 / F_z0. (The built-in
// tyre has no PTX2 and PTX3.)
TEST(tyre_transient_lengths_follow_the_load) {
    TyreCoefficients t = front_tyre();
    t.ptx2 = 0.3;
    t.ptx3 = 0.5;
    const double fz0 = t.fnomin * t.lfzo;
    for (const double load_n : {0.5 * fz0, fz0, 1.5 * fz0}) {
        const double dfz = (load_n - fz0) / fz0;
        const double expected =
            load_n * (t.ptx1 + 0.3 * dfz) * std::exp(-0.5 * dfz) * t.unloaded_radius / fz0 * t.lsgkp;
        CHECK(std::abs(relaxation_lengths(t, load_n).longitudinal_m / expected - 1) < 1e-9);
    }
}

// A wheel sliding mostly sideways, hardly rolling: its contact slips follow the direction of the slide over the
// distance slid, whatever it rolls, so that the patch's slip points the way the wheel slides.
TEST(tyre_transient_a_sideways_slide_turns_its_slips_over_the_distance_slid) {
    TyreConditions at = conditions();
    at.speed_m_s = 0.001;
    const WheelSlipVelocities wheel{.longitudinal_m_s = -1.5, .lateral_m_s = 2.6, .rolling_m_s = at.speed_m_s};
    TransientSlips contact = contact_at(-0.2, 3);
    CHECK(contact.relaxation.lateral_m <= 0.05);  // sliding
    for (int step = 0; step < 2000; step++) {     // 0.5 m sideways
        transient_tyre(front_tyre(), contact, wheel, 1e-4, at, 1);
    }
    CHECK(std::abs(contact.tan_alpha - 1) < 0.01);
    CHECK(std::abs(contact.kappa + 1.5 / 2.6) < 0.01);
}

// The low-speed damping only takes energy: what it adds to the carcass's force goes with the slip velocity, over slips
// on both sides of the peak and slides in any direction. On the falling branch, where more slip gives less force, it
// adds nothing.
TEST(tyre_transient_low_speed_damping_only_takes_energy) {
    TyreConditions at = conditions();
    at.speed_m_s = 0.1;
    int acting = 0;
    int idle = 0;
    for (const double kappa : {-0.9, -0.5, -0.2, -0.05, 0.01, 0.1, 0.4}) {
        for (const double tan_alpha : {-0.8, -0.1, 0.0, 0.05, 0.5}) {
            for (int direction = 0; direction < 12; direction++) {
                const double angle = direction * std::numbers::pi / 6;
                const WheelSlipVelocities wheel{.longitudinal_m_s = 0.05 * std::cos(angle),
                                                .lateral_m_s = 0.05 * std::sin(angle),
                                                .rolling_m_s = at.speed_m_s};
                TransientSlips contact{.kappa = kappa, .tan_alpha = tan_alpha};
                const TransientForce out = transient_tyre(front_tyre(), contact, wheel, 1e-4, at, 1);
                const double power_w =
                    (out.force.longitudinal_n - out.carcass.longitudinal_n) * wheel.longitudinal_m_s +
                    (out.force.lateral_n - out.carcass.lateral_n) * wheel.lateral_m_s;
                CHECK(power_w >= 0);
                (power_w > 0 ? acting : idle)++;
            }
        }
    }
    CHECK(acting > 100);
    CHECK(idle > 20);
}
