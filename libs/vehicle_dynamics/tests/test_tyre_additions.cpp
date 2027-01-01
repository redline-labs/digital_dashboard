// What the tyre does beyond MF 5.2's published equations: MF 6.1's terms, and the library's own additions: friction
// other than the dataset's, zero-slip forces that saturate with it, the sliding floor, the axle's compliance, the speed
// gradients, the mirrored fitting.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include "mctest/test.h"
#include "vehicle_dynamics/magic_formula.h"
#include "vehicle_dynamics/tyre_catalogue.h"

using namespace vehicle_dynamics;

namespace {

constexpr double kDegree = std::numbers::pi / 180;

// The tyre's force at pure slip, or at a pure slip angle (here positive pulls to the left).
double longitudinal_n(const TyreCoefficients& tyre, double kappa, double load_n, double friction = 1) {
    return magic_formula(tyre, kappa, 0, TyreConditions{.load_n = load_n, .friction = friction}).longitudinal_n;
}

double lateral_n(const TyreCoefficients& tyre, double slip_angle, double load_n, double friction = 1) {
    return magic_formula(tyre, 0, -slip_angle, TyreConditions{.load_n = load_n, .friction = friction}).lateral_n;
}

// Where a function of slip peaks, searched on a fine grid from 0 to `top`: {peak value, slip at the peak}.
template <typename F>
std::pair<double, double> peak_of(F force, double top) {
    std::pair<double, double> best{0, 0};

    for (int i = 1; i <= 4000; i++) {
        const double slip = top * i / 4000;
        const double value = force(slip);
        if (value > best.first) {
            best = {value, slip};
        }
    }

    return best;
}

// A test tyre with every MF 6.1 term in play: load, pressure, camber and speed, every scaling factor off 1.
TyreCoefficients mf61_test_tyre() {
    TyreCoefficients t;
    t.fnomin = 4000, t.nompres = 2.2e5, t.inflpres = 2.5e5, t.longvl = 16.7;
    t.lfzo = 1.05, t.lcx = 0.98, t.lmux = 0.95, t.lex = 1.02, t.lkx = 1.03, t.lcy = 1.01, t.lmuy = 0.97;
    t.ley = 0.99, t.lky = 1.04, t.lkyc = 0.9, t.lxal = 1.02, t.lyka = 0.98, t.lvyka = 1.1, t.lmuv = 0.05;
    t.pcx1 = 1.58, t.pdx1 = 1.10, t.pdx2 = -0.08, t.pdx3 = 2.0, t.pex1 = 0.30, t.pex2 = 0.05, t.pex3 = -0.02;
    t.pex4 = 0.10, t.pkx1 = 22, t.pkx2 = 1.5, t.pkx3 = -0.3, t.phx1 = 0.001, t.phx2 = -0.0005, t.pvx1 = 0.0002;
    t.pvx2 = 0.0001, t.ppx1 = -0.35, t.ppx2 = 0.05, t.ppx3 = -0.1, t.ppx4 = 0.06;
    t.rbx1 = 12.5, t.rbx2 = 9.0, t.rbx3 = 1.5, t.rcx1 = 1.02, t.rex1 = -0.4, t.rex2 = -0.3, t.rhx1 = 0.002;
    t.pcy1 = 1.35, t.pdy1 = 0.95, t.pdy2 = -0.12, t.pdy3 = 3.0, t.pey1 = -0.8, t.pey2 = -0.4, t.pey3 = 0.1;
    t.pey4 = -2.0, t.pey5 = 1.5, t.pky1 = -18.0, t.pky2 = 1.9, t.pky3 = 0.5, t.pky4 = 1.9, t.pky5 = 0.4;
    t.pky6 = -0.9, t.pky7 = -0.2, t.phy1 = 0.002, t.phy2 = 0.001, t.pvy1 = 0.01, t.pvy2 = -0.005, t.pvy3 = -0.2;
    t.pvy4 = -0.1, t.ppy1 = -0.6, t.ppy2 = 0.9, t.ppy3 = -0.1, t.ppy4 = 0.4, t.ppy5 = -0.2;
    t.rby1 = 10.0, t.rby2 = 7.5, t.rby3 = 0.002, t.rby4 = 1.0, t.rcy1 = 1.05, t.rey1 = 0.3, t.rey2 = 0.01;
    t.rhy1 = 0.001, t.rhy2 = 0.002, t.rvy1 = 0.05, t.rvy2 = 0.03, t.rvy3 = -0.2, t.rvy4 = 90, t.rvy5 = 1.9;
    t.rvy6 = 10;
    return t;
}

// A plain car tyre: the coefficients MF 6.1 cannot do without and no others, so that it is symmetric. Friction 1 at its
// nominal load, falling with the load.
TyreCoefficients plain_tyre() {
    TyreCoefficients tyre;
    tyre.unloaded_radius = 0.327, tyre.fnomin = 4500;
    tyre.pcx1 = 1.6, tyre.pdx1 = 1, tyre.pdx2 = -0.1, tyre.pex1 = 0.34, tyre.pkx1 = 25;
    tyre.rbx1 = 16, tyre.rbx2 = 9.7, tyre.rcx1 = 1;
    tyre.pcy1 = 1.48, tyre.pdy1 = 1, tyre.pdy2 = -0.1, tyre.pey1 = -1.2, tyre.pky1 = -27.31, tyre.pky2 = 2;
    tyre.rby1 = 18, tyre.rby2 = 7.9, tyre.rcy1 = 1;
    return tyre;
}

}  // namespace

// The formula against values computed independently from Pacejka's MF 6.1 equations (Tire and Vehicle Dynamics, 3rd
// ed., 4.3.2) for a test tyre with every term in play: load, pressure, camber and speed, every scaling factor off 1;
// with the library's degressive stiffnesses and, off the dataset's friction, its friction-consistent combined-slip
// weights.
TEST(tyre_mf61_reference) {
    const TyreCoefficients t = mf61_test_tyre();

    struct Case {
        double kappa, alpha, camber_deg, load_n, friction, speed, fx, fy;
    };
    const Case cases[] = {
        {-0.08, 0.05235987755982989, 2.0, 4800, 1.0, 25, -3676.33816, -2262.15156},
        // on a road of 0.6 the combined-slip weights take the slips scaled by (1 + 9 lambda*_1) / (1 + 9 lambda*_0.6),
        // the similarity method's (the published weights at the raw slips give 1327.41627, 1119.66292), the
        // kappa-induced side force the raw slip (scaled too it gives 978.39601), and the zero-slip shifts S_Vx, S_Vy
        // keep S_V / s outside the sine, the rest through the curve (the library's extension: with the shifts as
        // published, 1248.79755, 979.26557)
        {0.15, -0.10471975511965978, -1.0, 3000, 0.6, 10, 1248.67195, 971.15141},
        {-1.0, 0.017453292519943295, 0.0, 5500, 1.0, 30, -3895.0669, -129.022217},
    };

    for (const Case& c : cases) {
        const TyreForce force = magic_formula(t, c.kappa, c.alpha,
                                              TyreConditions{.load_n = c.load_n,
                                                             .camber_rad = c.camber_deg * std::numbers::pi / 180,
                                                             .friction = c.friction,
                                                             .speed_m_s = c.speed});
        CHECK(std::abs(force.longitudinal_n - c.fx) < 1e-3);
        CHECK(std::abs(force.lateral_n - c.fy) < 1e-3);
    }
}

// At zero slip and small slips, on the test surface, the dry road (0.8), wet (0.4), snow (0.24) and glare ice (0.056),
// the formula's forces are the MF 6.1 equations' (Pacejka, 3rd ed., 4.3.2) with the library's two changes:
// the zero-slip shifts (PVX, PVY: conicity, camber) and the stiffnesses take the degressive lambda'_mu (4.E8, 4.E18,
// 4.E29), the peaks the friction; the combined-slip weights take the similarity-scaled slips (the kappa-induced side
// force the raw kappa); and of the zero-slip shifts only S_V / s stays outside the sine, the rest shifting the curve by
// itself over the curve's slope at zero (the library's extension of MF 6.1: a zero-slip force that saturates with the
// friction). Values from an independent transcription of the equations with the same extension (which, given the
// published weights and shifts, reproduces the cases of tyre_mf61_reference, and without the extension the values as
// published: on the test surface the two agree to the bit, at 0.8 the zero-slip forces 90.56804, -143.98259 as
// published against 90.56793, -143.99065 here, on glare ice 32.38543, -90.98067 against 32.38066, -92.02957, MF's
// zero-slip forces to first order); the test tyre at 4.8 kN, 1 degree of camber, 20 m/s. To 1e-3 N.
TEST(tyre_mf61_low_friction_reference) {
    const TyreCoefficients t = mf61_test_tyre();
    struct Case {
        double friction, kappa, alpha_deg, fx, fy;
    };
    const Case cases[] = {
        {1.0, 0, 0, 93.07128, -146.07088},          {1.0, 0, 0.5, 92.20452, -640.04425},
        {1.0, -0.01, 0, -886.57918, -188.29650},    {1.0, -0.01, -1.0, -869.41779, 816.82041},
        {1.0, 0.02, 0.5, 1926.43189, -559.89694},   {0.8, 0, 0, 90.56793, -143.99065},
        {0.8, 0, 0.5, 89.39252, -623.28065},        {0.8, -0.01, 0, -857.42023, -177.34762},
        {0.8, -0.01, -1.0, -831.88189, 795.22875},  {0.8, 0.02, 0.5, 1814.63278, -554.82362},
        {0.4, 0, 0, 79.81985, -134.99177},          {0.4, 0, 0.5, 77.02691, -548.52307},
        {0.4, -0.01, 0, -727.03130, -149.32033},    {0.4, -0.01, -1.0, -658.95605, 676.93614},
        {0.4, 0.02, 0.5, 1336.11819, -483.98531},   {0.24, 0, 0, 68.89826, -125.70920},
        {0.24, 0, 0.5, 64.29778, -468.83624},       {0.24, -0.01, 0, -593.25316, -130.59249},
        {0.24, -0.01, -1.0, -488.55774, 545.50981}, {0.24, 0.02, 0.5, 932.84671, -389.99987},
        {0.056, 0, 0, 32.38066, -92.02957},         {0.056, 0, 0.5, 25.36834, -198.83662},
        {0.056, -0.01, 0, -216.27545, -80.71424},   {0.056, -0.01, -1.0, -125.58347, 177.60244},
        {0.056, 0.02, 0.5, 230.58580, -129.52492},
    };

    for (const Case& c : cases) {
        const TyreForce force = magic_formula(
            t, c.kappa, c.alpha_deg * std::numbers::pi / 180,
            TyreConditions{
                .load_n = 4800, .camber_rad = std::numbers::pi / 180, .friction = c.friction, .speed_m_s = 20});
        CHECK(std::abs(force.longitudinal_n - c.fx) < 1e-3);
        CHECK(std::abs(force.lateral_n - c.fy) < 1e-3);
    }
}

// The library's extension of MF 6.1: a zero-slip force saturates with the friction. A plain tyre given conicity and a
// longitudinal shift alone (PVY1 0.01, PVX1 0.005: no ply steer, no camber), from the test surface to glare ice (0.02):
// at zero slip its forces are MF 6.1's vertical shifts as published, S_V = F_z PV1 lambda'_mu (4.E18, 4.E29, lambda'_mu
// = 10 mu / (1 + 9 mu)), to within 0.5 % (the curve's second order in the part that goes through it; 0.3 % on glare
// ice), and at the lateral peak the shift's share of the peak is the test surface's, PVY1 / mu_y, on every road (as
// published it grows by lambda'_mu / lambda*_mu: 8.5 times the test surface's on glare ice).
TEST(tyre_zero_slip_forces_saturate_with_the_friction) {
    TyreCoefficients tyre = plain_tyre();
    tyre.pvy1 = 0.01;
    tyre.pvx1 = 0.005;
    const double load = tyre.fnomin;
    // the peak and where it is, on a grid and then on a grid 4000 times finer about it
    auto refined_peak = [](auto force, double top) {
        const auto [coarse, at] = peak_of(force, top);
        const double cell = top / 4000;
        double best = coarse;
        for (int i = -4000; i <= 4000; i++) {
            best = std::max(best, force(at + cell * i / 4000));
        }
        return best;
    };
    const double test_surface_share = 0.01 / (peak_lateral_force(tyre, TyreConditions{.load_n = load}) / load);

    for (double friction : {1.0, 0.5, 0.1, 0.02}) {
        const TyreConditions road{.load_n = load, .friction = friction};
        const double degressive = 10 * friction / (1 + 9 * friction);
        const TyreForce zero_slip = magic_formula(tyre, 0, 0, road);
        CHECK(std::abs(zero_slip.longitudinal_n - load * 0.005 * degressive) < 0.005 * load * 0.005 * degressive);
        CHECK(std::abs(zero_slip.lateral_n - load * 0.01 * degressive) < 0.005 * load * 0.01 * degressive);

        const double peak_y = peak_lateral_force(tyre, road);
        const double peak = refined_peak([&](double alpha) { return lateral_n(tyre, alpha, load, friction); },
                                         20 * std::numbers::pi / 180);
        CHECK(std::abs((peak - peak_y) / peak_y - test_surface_share) < 1e-6);
    }
}

// A tyre fitted on the other side of the car from the one it was measured as is mirrored: a tyre that pulls left
// rolling straight (conicity, ply steer) pulls right when turned round, so on the car the two sides cancel.
TEST(tyre_mirrored_on_the_other_side) {
    TyreCoefficients tyre = plain_tyre();
    tyre.phy1 = 0.003;
    tyre.pvy1 = 0.01;
    const TyreForce left = magic_formula(tyre, 0, 0, TyreConditions{.load_n = 4000});
    const TyreForce right = magic_formula(tyre, 0, 0, TyreConditions{.load_n = 4000, .fitted_on = TyreSide::kRight});
    CHECK(std::abs(left.lateral_n) > 10);
    CHECK(std::abs(left.lateral_n + right.lateral_n) < 1e-9);
}

// Combined slip: braked to a lock the lateral grip all but vanishes, so a locked front axle cannot steer; braking at
// a slip angle costs lateral force, cornering costs braking force, and the sum stays within the friction.
TEST(tyre_combined_slip) {
    const TyreCoefficients tyre = plain_tyre();
    const TyreConditions at{.load_n = 4000};
    const TyreForce rolling = magic_formula(tyre, 0, -4 * kDegree, at);
    const TyreForce locked = magic_formula(tyre, -1, -4 * kDegree, at);
    const TyreForce braked = magic_formula(tyre, -0.05, -4 * kDegree, at);
    const TyreForce straight = magic_formula(tyre, -0.05, 0, at);
    CHECK(rolling.lateral_n > 0.7 * at.load_n);
    CHECK(locked.lateral_n > 0 && locked.lateral_n < 0.1 * rolling.lateral_n);
    CHECK(locked.longitudinal_n < -0.65 * at.load_n);
    CHECK(braked.lateral_n < rolling.lateral_n);
    CHECK(braked.longitudinal_n > straight.longitudinal_n);  // less braking force, in the curve
    CHECK(std::hypot(braked.longitudinal_n, braked.lateral_n) < 1.03 * at.load_n);
}

// On a slippery road the force peaks at the road's friction, at a smaller slip than on the dry: the stiffnesses fall
// by the degressive factor 10 mu / (1 + 9 mu), not in proportion.
TEST(tyre_low_friction) {
    const TyreCoefficients tyre = plain_tyre();
    const double load = tyre.fnomin;
    const auto [dry_peak, dry_slip] = peak_of([&](double kappa) { return longitudinal_n(tyre, kappa, load); }, 1.0);

    for (double mu : {0.5, 0.2, 0.1}) {
        const auto [peak, slip] = peak_of([&](double kappa) { return longitudinal_n(tyre, kappa, load, mu); }, 1.0);
        CHECK(std::abs(peak - mu * dry_peak) < 0.01 * mu * dry_peak);
        CHECK(slip < dry_slip);
        const double degressive = 10 * mu / (1 + 9 * mu);
        CHECK(std::abs(cornering_stiffness(tyre, load, mu) - degressive * cornering_stiffness(tyre, load)) < 1e-6);
    }
}

// The combined-slip weights are floored at 0: the Continental's RCY1 (1.12) would turn a locked wheel's lateral force
// against its slip angle. Locked, only the small kappa-induced side force is left; at 10 % braking slip, where the
// combined-slip tests measure, the weight is the formula's.
TEST(tyre_locked_wheel_keeps_its_side) {
    const TyreCoefficients& tyre = *find_tyre("conti-sc5-255-35r19")->coefficients;
    const TyreConditions at{.load_n = 4300, .speed_m_s = tyre.longvl};
    for (double degrees : {1.0, 2.0, 4.0, 6.0}) {
        const double free = magic_formula(tyre, 0, degrees * kDegree, at).lateral_n;
        const double locked = magic_formula(tyre, -1, degrees * kDegree, at).lateral_n;
        const double braked = magic_formula(tyre, -0.1, degrees * kDegree, at).lateral_n;
        CHECK(std::abs(locked) < 0.01 * at.load_n);
        CHECK(std::abs(locked) < 0.1 * std::abs(free));
        CHECK(braked / free > 0.3 && braked / free < 0.8);
    }
}

// Past its peak a tyre's force falls no lower than what its tread gives sliding: the dataset's locked wheel, or the
// road's sliding fraction if higher, in either direction. On a wet road the Continental's lateral curve would
// otherwise fall to a third of its peak at 20 degrees (the formula's fall-off past the measured range).
TEST(tyre_sliding_floor) {
    const TyreCoefficients& tyre = *find_tyre("conti-sc5-265-30r19")->coefficients;
    for (double sliding : {0.0, 0.65}) {
        const TyreConditions at{.load_n = 4200, .friction = 0.4, .sliding = sliding, .speed_m_s = tyre.longvl};
        const double peak_x = peak_longitudinal_force(tyre, at);
        const double locked = -magic_formula(tyre, -1, 0, at).longitudinal_n;
        const double spinning = magic_formula(tyre, 3, 0, at).longitudinal_n;
        CHECK(locked >= sliding * peak_x - 1e-6);
        CHECK(spinning >= 0.99 * locked);  // the sliding friction, driving too

        double peak_y = 0;
        for (double degrees = 0.25; degrees <= 30; degrees += 0.25) {
            peak_y = std::max(peak_y, -magic_formula(tyre, 0, degrees * kDegree, at).lateral_n);
        }

        for (double degrees : {20.0, 45.0, 89.0}) {
            // (less the curve's small vertical shift, its ply steer)
            CHECK(-magic_formula(tyre, 0, degrees * kDegree, at).lateral_n >= locked - 0.01 * at.load_n);
        }

        CHECK(peak_y > locked);
    }

    // on a road (a sliding fraction given) the braking force falls from the peak to the sliding fraction at a lock in
    // proportion to the slip, as Burckhardt's asphalt curves do; the sandpaper's 0.69 at 30 % slip becomes 0.9
    const TyreConditions road{.load_n = 4200, .friction = 0.8, .sliding = 0.65, .speed_m_s = tyre.longvl};
    const double road_peak = peak_longitudinal_force(tyre, road);
    CHECK(-magic_formula(tyre, -0.3, 0, road).longitudinal_n > 0.88 * road_peak);
    CHECK(std::abs(-magic_formula(tyre, -1, 0, road).longitudinal_n - 0.65 * road_peak) < 0.01 * road_peak);
}

// An axle's cornering stiffness scale is a compliance in series with its tyres: at small slip angles the axle is that
// many times as stiff, while the peak force stays the tyre's, reached at a larger (scale below 1) or smaller slip
// angle by the compliance's steer alone, not by a compressed curve.
TEST(tyre_stiffness_scale_is_a_compliance) {
    const TyreCoefficients& tyre = *find_tyre("conti-sc5-265-30r19")->coefficients;
    auto lateral = [&](double scale, double degrees) {
        return -magic_formula(tyre, 0, degrees * kDegree,
                              TyreConditions{.load_n = 4200, .cornering_stiffness_scale = scale, .speed_m_s = 11})
                    .lateral_n;
    };
    auto peak = [&](double scale) {
        std::pair<double, double> best{0, 0};
        for (double degrees = 0.05; degrees < 30; degrees += 0.05) {
            best = std::max(best, std::pair{lateral(scale, degrees), degrees});
        }

        return best;
    };

    const auto [free_peak, free_angle] = peak(1);
    for (double scale : {0.8, 1.3}) {
        // the slope across zero (the tyre's ply steer offsets the force itself)
        auto slope = [&](double s) { return lateral(s, 0.2) - lateral(s, -0.2); };
        CHECK(std::abs(slope(scale) / slope(1) - scale) < 0.01 * scale);
        const auto [scaled_peak, scaled_angle] = peak(scale);
        CHECK(std::abs(scaled_peak / free_peak - 1) < 0.002);
        // the compliance's steer at the peak: (1/scale - 1) times the peak force over the tyre's stiffness
        const double steer_deg = (1 / scale - 1) * free_peak / cornering_stiffness(tyre, 4200, 1, 11) / kDegree;
        CHECK(std::abs(scaled_angle - (free_angle + steer_deg)) < 0.2);
    }
}

// The compliance's steer turns the tyre further round than the axle's slip angle, and near 90 degrees of a sideways
// slide past it: the side force must still oppose the slide, at every slip angle up to 90 degrees and on every road,
// load and scale. (A steer that turned the angle's tangent negative there would push the car along its slide.)
TEST(tyre_compliance_keeps_the_side_force_against_the_slide_to_90_degrees) {
    const TyreCoefficients& tyre = *find_tyre("conti-sc5-265-30r19")->coefficients;

    for (double scale : {0.82, 1.0, 1.3}) {
        for (double load : {2000.0, 4300.0, 7000.0}) {
            for (double friction : {0.2, 1.0}) {
                const TyreConditions at{
                    .load_n = load, .friction = friction, .cornering_stiffness_scale = scale, .speed_m_s = 3};
                double smallest = 1e9;  // the smallest side force past the peak, against the slide
                // slip angles by their tangents, up to a sideways speed of 100 m/s over a rolling speed
                // of 1e-9 m/s. Exactly 90 degrees is outside it: there
                // the curve's B x - E (B x - atan(B x)) cancels at E = 1 (tan(pi/2) is 1.6e16 in a double).
                for (double tangent : {0.364, 1.0, 1.73, 3.7, 11.4, 57.3, 114.6, 145.0, 573.0, 5730.0, 1e6, 1e11}) {
                    for (double kappa : {0.0, 0.035, -1.0}) {
                        // (sliding to the right: the force pulls to the left)
                        const double force = magic_formula(tyre, kappa, -std::atan(tangent), at).lateral_n;
                        CHECK(force > 0);
                        if (kappa == 0) {
                            smallest = std::min(smallest, force);
                        }
                    }
                }

                // and past the peak it stays on the sliding floor: no slip angle drops it towards zero
                const double at_20 = magic_formula(tyre, 0, -20 * kDegree, at).lateral_n;
                CHECK(smallest > 0.5 * at_20);
            }
        }
    }
}

// The speed gradients: as measured at LONGVL; the stiffnesses and the friction fall linearly above it.
TEST(tyre_speed_gradients) {
    const TyreCoefficients& tyre = *find_tyre("conti-sc5-255-35r19")->coefficients;
    TyreCoefficients without = tyre;
    without.lmuxspeedgrad = without.lmuyspeedgrad = without.lkxspeedgrad = without.lkyspeedgrad = 0;
    const double load = 4300;
    const double fast = 30;  // m/s
    CHECK_EQ(cornering_stiffness(tyre, load, 1, tyre.longvl), cornering_stiffness(without, load, 1, tyre.longvl));
    const double factor = cornering_stiffness(tyre, load, 1, fast) / cornering_stiffness(without, load, 1, fast);
    CHECK(std::abs(factor - (1 + tyre.lkyspeedgrad * (fast - tyre.longvl))) < 1e-12);
    const double peak = peak_longitudinal_force(tyre, TyreConditions{.load_n = load, .speed_m_s = fast}) /
                        peak_longitudinal_force(without, TyreConditions{.load_n = load, .speed_m_s = fast});
    CHECK(std::abs(peak - (1 + tyre.lmuxspeedgrad * (fast - tyre.longvl))) < 1e-12);
}

// The inflation pressure is an MF 6.1 term (Pacejka, Tire and Vehicle Dynamics, 3rd ed., 4.3.2): with pressure
// coefficients, a tyre run below its nominal pressure gives other forces. MF 5.2 (PAC2002) has no pressure terms (they
// came with MF-Tyre 6.1, Besselink, Schmeitz and Pacejka, Vehicle System Dynamics 48 sup. 1, 2010), so a 5.2 set
// ignores the pressure even with pressure coefficients in it; and without a nominal pressure (NOMPRES) the pressure
// changes nothing either.
TEST(tyre_pressure_acts_only_against_a_nominal_pressure) {
    TyreCoefficients tyre = mf61_test_tyre();
    tyre.inflpres = tyre.nompres;
    TyreCoefficients soft = tyre;
    soft.inflpres = 0.8 * tyre.nompres;
    const TyreConditions at{.load_n = 4000};
    constexpr double kSlip = 0.05;
    constexpr double kSlipAngle = 0.03;

    const TyreForce nominal = magic_formula(tyre, kSlip, kSlipAngle, at);
    const TyreForce underinflated = magic_formula(soft, kSlip, kSlipAngle, at);
    CHECK(std::abs(underinflated.longitudinal_n - nominal.longitudinal_n) > 10);
    CHECK(std::abs(underinflated.lateral_n - nominal.lateral_n) > 10);

    TyreCoefficients edition_52 = tyre;
    TyreCoefficients edition_52_soft = soft;
    edition_52.model = TyreModel::kMf52;
    edition_52_soft.model = TyreModel::kMf52;
    const TyreForce mf52 = magic_formula(edition_52, kSlip, kSlipAngle, at);
    const TyreForce mf52_soft = magic_formula(edition_52_soft, kSlip, kSlipAngle, at);
    CHECK_EQ(mf52_soft.longitudinal_n, mf52.longitudinal_n);
    CHECK_EQ(mf52_soft.lateral_n, mf52.lateral_n);

    tyre.nompres = 0;
    soft.nompres = 0;
    const TyreForce without_nominal = magic_formula(tyre, kSlip, kSlipAngle, at);
    const TyreForce without_nominal_soft = magic_formula(soft, kSlip, kSlipAngle, at);
    CHECK_EQ(without_nominal_soft.longitudinal_n, without_nominal.longitudinal_n);
    CHECK_EQ(without_nominal_soft.lateral_n, without_nominal.lateral_n);
}

// The slopes a transient tyre takes are the force's own derivatives, the lateral one through the axle's compliance.
TEST(tyre_slopes_are_the_forces_derivatives) {
    const TyreCoefficients& tyre = *find_tyre("conti-sc5-265-30r19")->coefficients;
    for (const double scale : {0.82, 1.0, 1.3}) {
        const TyreConditions at{.load_n = 4300, .friction = 0.8, .cornering_stiffness_scale = scale, .speed_m_s = 20};
        constexpr double kKappa = -0.03;
        constexpr double kTangent = 0.04;
        constexpr double kStep = 1e-4;
        TyreSlopes slopes;
        const TyreForce here = magic_formula(tyre, kKappa, -std::atan(kTangent), at, slopes);
        const TyreForce slid = magic_formula(tyre, kKappa, -std::atan(kTangent + kStep), at);
        const TyreForce slipped = magic_formula(tyre, kKappa - kStep, -std::atan(kTangent), at);
        const double lateral = (slid.lateral_n - here.lateral_n) / kStep;
        CHECK(lateral > 10000);
        CHECK(std::abs(slopes.lateral - lateral) < 0.03 * lateral);
        // (the longitudinal one at the tyre's slip angle held: the compliance's turn with the slip left out)
        const double longitudinal = (here.longitudinal_n - slipped.longitudinal_n) / kStep;
        CHECK(std::abs(slopes.longitudinal - longitudinal) < 0.03 * longitudinal);
    }
}
