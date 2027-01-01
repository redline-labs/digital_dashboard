// The tyre against the Magic Formula as published, evaluated here from the measured tyre's own property file (the
// Continental SportContact 5 255/35 R19: MF 5.2, FITTYP 6). The reference below is a separate, straightforward
// transcription of MF-Tyre 5.2's steady-state equations (Pacejka, Tyre and Vehicle Dynamics, 2nd ed., 4.3.2, equations
// 4.E1..4.E67; the same set as MSC's PAC2002), with no turn slip and every scaling factor the file's (all 1). The
// library's own additions (the degressive friction factor at a friction other than 1, the sliding floor past the peak,
// the speed gradients away from LONGVL, the axle's compliance) are switched off by running at friction 1, LONGVL,
// scale 1 and before the curves' peaks; they and the MF 6.1 path have their tests in test_tyre_additions.cpp.
#include <algorithm>
#include <cmath>
#include <numbers>

#include "mctest/test.h"
#include "vehicle_dynamics/magic_formula.h"
#include "vehicle_dynamics/tyre_catalogue.h"

using namespace vehicle_dynamics;

namespace {

constexpr double kDegree = std::numbers::pi / 180;

const TyreCoefficients& measured_continental() {
    return *find_tyre("conti-sc5-255-35r19")->coefficients;
}

double sgn(double x) {
    return x < 0 ? -1 : 1;
}

// MF 5.2's curve: D sin(C atan(B x - E (B x - atan(B x)))), and the angle inside the sine (past pi/2 the curve has
// passed its peak).
double mf_angle(double b, double c, double e, double x) {
    return c * std::atan(b * x - e * (b * x - std::atan(b * x)));
}

// One evaluation of the reference: the pure-slip forces, the combined ones and the curves' angles.
struct ReferenceForces {
    double fx0;
    double fy0;
    double fx;
    double fy;
    double angle_x;  // the pure curves' angles: |angle| <= pi/2 before the peak
    double angle_y;
    double peak_x;  // D_x, D_y
    double peak_y;
    double slip_stiffness;       // K_x (N per unit slip)
    double cornering_stiffness;  // K_y_alpha (N/rad, negative in ISO axes)
};

// MF-Tyre 5.2 / PAC2002 (ISO axes, alpha* = tan(alpha) for a wheel rolling forwards, gamma in radians).
ReferenceForces mf52(const TyreCoefficients& t, double kappa, double alpha, double gamma, double fz) {
    const double fz0 = t.fnomin;
    const double dfz = (fz - fz0) / fz0;
    const double tan_alpha = std::tan(alpha);

    // pure longitudinal slip (4.E9..4.E18)
    const double shx = t.phx1 + t.phx2 * dfz;
    const double kappa_x = kappa + shx;
    const double cx = t.pcx1;
    const double mux = (t.pdx1 + t.pdx2 * dfz) * (1 - t.pdx3 * gamma * gamma);
    const double dx = mux * fz;
    const double ex = std::min(1.0, (t.pex1 + t.pex2 * dfz + t.pex3 * dfz * dfz) * (1 - t.pex4 * sgn(kappa_x)));
    const double kx = fz * (t.pkx1 + t.pkx2 * dfz) * std::exp(t.pkx3 * dfz) * t.lkx;
    const double bx = kx / (cx * dx);
    const double svx = fz * (t.pvx1 + t.pvx2 * dfz);
    const double angle_x = mf_angle(bx, cx, ex, kappa_x);
    const double fx0 = dx * std::sin(angle_x) + svx;

    // pure side slip (4.E19..4.E30), MF 5.2's camber terms: PHY3 shifts the curve, PVY3/4 lift it
    const double kya =
        t.pky1 * fz0 * std::sin(2 * std::atan(fz / (t.pky2 * fz0))) * (1 - t.pky3 * std::abs(gamma)) * t.lky;
    const double shy = t.phy1 + t.phy2 * dfz + t.phy3 * gamma;
    const double svy = fz * ((t.pvy1 + t.pvy2 * dfz) + (t.pvy3 + t.pvy4 * dfz) * gamma);
    const double alpha_y = tan_alpha + shy;
    const double cy = t.pcy1;
    const double muy = (t.pdy1 + t.pdy2 * dfz) * (1 - t.pdy3 * gamma * gamma);
    const double dy = muy * fz;
    const double ey = std::min(1.0, (t.pey1 + t.pey2 * dfz) * (1 - (t.pey3 + t.pey4 * gamma) * sgn(alpha_y)));
    const double by = kya / (cy * dy);
    const double angle_y = mf_angle(by, cy, ey, alpha_y);
    const double fy0 = dy * std::sin(angle_y) + svy;

    // combined slip (4.E50..4.E67): each pure force weighted by the other direction's slip
    auto weight = [](double b, double c, double e, double shift, double x) {
        return std::cos(mf_angle(b, c, e, x + shift)) / std::cos(mf_angle(b, c, e, shift));
    };
    const double bxa = t.rbx1 * std::cos(std::atan(t.rbx2 * kappa));
    const double gxa = weight(bxa, t.rcx1, t.rex1 + t.rex2 * dfz, t.rhx1, tan_alpha);
    const double byk = t.rby1 * std::cos(std::atan(t.rby2 * (tan_alpha - t.rby3)));
    const double gyk = weight(byk, t.rcy1, t.rey1 + t.rey2 * dfz, t.rhy1 + t.rhy2 * dfz, kappa);
    const double dvyk = muy * fz * (t.rvy1 + t.rvy2 * dfz + t.rvy3 * gamma) * std::cos(std::atan(t.rvy4 * tan_alpha));
    const double svyk = dvyk * std::sin(t.rvy5 * std::atan(t.rvy6 * kappa));

    return {.fx0 = fx0,
            .fy0 = fy0,
            .fx = gxa * fx0,
            .fy = gyk * fy0 + svyk,
            .angle_x = angle_x,
            .angle_y = angle_y,
            .peak_x = dx,
            .peak_y = dy,
            .slip_stiffness = kx,
            .cornering_stiffness = kya};
}

// The library's tyre where none of its additions act: the dataset's own friction, at the measurement speed, no axle
// compliance, fitted on the side it was measured as.
TyreForce tyre_force(const TyreCoefficients& t, double kappa, double alpha, double gamma, double fz) {
    const TyreConditions at{.load_n = fz, .camber_rad = gamma, .speed_m_s = t.longvl, .fitted_on = t.measured_as};
    return magic_formula(t, kappa, alpha, at);
}

}  // namespace

// The coefficients the reference reads are the property file's: the reader is not what is tested here, so a few of them
// are tied to the file's text.
TEST(tyre_reference_reads_the_shipped_property_file) {
    const TyreCoefficients& t = measured_continental();

    CHECK(t.model == TyreModel::kMf52);
    CHECK(t.measured_as == TyreSide::kRight);
    CHECK_EQ(t.fnomin, 6500.0);
    CHECK_EQ(t.longvl, 11.0);
    CHECK_EQ(t.pdx1, 1.33859);
    CHECK_EQ(t.pkx1, 29.9787);
    CHECK_EQ(t.pky1, -25.402);
    CHECK_EQ(t.pky2, 1.74073);
    CHECK_EQ(t.pky4, 2.0);  // MF 5.2 has no PKY4: the default is 5.2's fixed 2
    CHECK_EQ(t.pcy1, 2.22687);
    CHECK_EQ(t.rvy1, -1280.39);
    CHECK_EQ(t.lmuv, 0.0);
    CHECK_EQ(t.lky, 1.0);
}

// Hand-computed at the nominal load (dfz = 0), upright: the peaks D = PDX1 Fz0 and PDY1 Fz0, the slip stiffness
// K_x = PKX1 Fz0 and the cornering stiffness K_y = PKY1 Fz0 sin(2 atan(1 / PKY2)) (MF 5.2's PKY4 of 2).
// 1.33859 x 6500 = 8700.835 N; 29.9787 x 6500 = 194861.55 N; -25.402 x 6500 x sin(2 atan(1 / 1.74073)) = -142633.8
// N/rad (MF 5.2 takes the slip angle's tangent, so the slope at zero is K_y per unit of tan alpha).
TEST(tyre_nominal_load_peaks_and_stiffnesses_by_hand) {
    const TyreCoefficients& t = measured_continental();
    constexpr double kLoad = 6500;
    constexpr double kSmall = 1e-5;

    CHECK(std::abs(peak_longitudinal_force(t, TyreConditions{.load_n = kLoad, .speed_m_s = t.longvl}) - 8700.835) <
          1e-6);
    CHECK(std::abs(cornering_stiffness(t, kLoad, 1, t.longvl) - 142633.797) < 1e-3);

    // the slopes across zero (central differences: the shifts PHY1, PVY1 offset the curves themselves); the curves'
    // third-order terms leave them about 1e-7 off at 1e-5
    const double slip_slope =
        (tyre_force(t, kSmall, 0, 0, kLoad).longitudinal_n - tyre_force(t, -kSmall, 0, 0, kLoad).longitudinal_n) /
        (2 * kSmall);
    const double cornering_slope =
        (tyre_force(t, 0, kSmall, 0, kLoad).lateral_n - tyre_force(t, 0, -kSmall, 0, kLoad).lateral_n) / (2 * kSmall);
    CHECK(std::abs(slip_slope / 194861.55 - 1) < 1e-4);
    CHECK(std::abs(cornering_slope / -142633.797 - 1) < 2e-3);  // PHY1's shift moves the slope off its zero a little

    // the lateral peak to the right (a positive slip angle): -D_y + SV_y, SV_y = Fz0 PVY1, so 7649.59 + 20.94 N
    double peak_y = 0;
    for (double degrees = 0.01; degrees < 15; degrees += 0.01) {
        peak_y = std::min(peak_y, tyre_force(t, 0, degrees * kDegree, 0, kLoad).lateral_n);
    }

    CHECK(std::abs(-peak_y - (7649.59 + 6500 * 0.00322141)) < 0.5);
}

// Pure and combined slip over the loads, cambers and slips a car's tyre runs at, before the curves' peaks: the
// library's forces are the reference's to round-off. The same equations evaluated twice, so the tolerance is a
// millionth of the load: what reordering the arithmetic can move.
TEST(tyre_forces_follow_the_published_mf52_equations) {
    const TyreCoefficients& t = measured_continental();
    int compared = 0;

    for (double fz : {1500.0, 3600.0, 4300.0, 6500.0, 9000.0}) {
        const double tolerance = 1e-6 * fz;

        for (double gamma_deg : {-3.0, 0.0, 1.5}) {
            const double gamma = gamma_deg * kDegree;

            for (double kappa : {-0.08, -0.03, -0.005, 0.0, 0.01, 0.04, 0.07}) {
                for (double alpha_deg : {-5.0, -2.0, -0.3, 0.0, 0.4, 1.5, 4.0}) {
                    const double alpha = alpha_deg * kDegree;
                    const ReferenceForces reference = mf52(t, kappa, alpha, gamma, fz);
                    if (std::abs(reference.angle_x) > std::numbers::pi / 2 ||
                        std::abs(reference.angle_y) > std::numbers::pi / 2) {
                        continue;  // past a peak: the sliding floor may act
                    }

                    const TyreForce pure_x = tyre_force(t, kappa, 0, gamma, fz);
                    const TyreForce combined = tyre_force(t, kappa, alpha, gamma, fz);
                    const ReferenceForces pure_reference = mf52(t, kappa, 0, gamma, fz);
                    const ReferenceForces lateral_reference = mf52(t, 0, alpha, gamma, fz);
                    const TyreForce pure_y = tyre_force(t, 0, alpha, gamma, fz);

                    CHECK(std::abs(pure_x.longitudinal_n - pure_reference.fx) < tolerance);
                    CHECK(std::abs(pure_y.lateral_n - lateral_reference.fy) < tolerance);
                    CHECK(std::abs(combined.longitudinal_n - reference.fx) < tolerance);
                    CHECK(std::abs(combined.lateral_n - reference.fy) < tolerance);
                    compared++;
                }
            }
        }
    }

    CHECK(compared > 400);  // most of the grid lies before the peaks
}

// The curves' peaks, value and position: the largest braking force and the slip it peaks at are the
// reference's (the slip where its angle reaches pi/2, found here by bisection), at three loads. The peak slip moves
// with the load (the stiffness grows less than the peak), so a wrong load dependence shows here.
TEST(tyre_peaks_sit_where_the_published_formula_puts_them) {
    const TyreCoefficients& t = measured_continental();

    for (double fz : {2500.0, 4300.0, 6500.0}) {
        // the reference's peak braking slip: angle_x(kappa) = -pi/2
        double low = -0.5;
        double high = 0;
        for (int i = 0; i < 80; i++) {
            const double mid = (low + high) / 2;
            (mf52(t, mid, 0, 0, fz).angle_x < -std::numbers::pi / 2 ? low : high) = mid;
        }

        const double reference_slip = (low + high) / 2;
        const double reference_peak = -mf52(t, reference_slip, 0, 0, fz).fx;

        double found_peak = 0;
        double found_slip = 0;
        for (double kappa = -0.0001; kappa > -0.5; kappa -= 0.0001) {
            const double force = -tyre_force(t, kappa, 0, 0, fz).longitudinal_n;
            if (force > found_peak) {
                found_peak = force;
                found_slip = kappa;
            }
        }

        CHECK(std::abs(found_peak - reference_peak) < 1e-3 * fz);
        CHECK(std::abs(found_slip - reference_slip) < 0.002);
        CHECK(reference_slip < -0.05 && reference_slip > -0.2);  // a car tyre's: 5 to 20 % slip
    }
}

// The ISO signs (TYDEX W axes, which the property file's coefficients are fitted in): a driven tyre (kappa > 0)
// pushes forwards, a braked one back; a positive slip angle (the wheel moving to the left of its heading) pulls to the
// right; camber with the top leaning to the right (positive) pulls to the right, rolling straight. And how the
// left/right fitting mirrors a tyre: fitted on the side it was not measured as, its lateral force at
// (alpha, gamma) is the measured side's at (-alpha, -gamma), turned round.
TEST(tyre_iso_signs_and_left_right_mirroring) {
    const TyreCoefficients& t = measured_continental();
    constexpr double kLoad = 4300;

    CHECK(tyre_force(t, 0.05, 0, 0, kLoad).longitudinal_n > 0.5 * kLoad);
    CHECK(tyre_force(t, -0.05, 0, 0, kLoad).longitudinal_n < -0.5 * kLoad);
    CHECK(tyre_force(t, 0, 3 * kDegree, 0, kLoad).lateral_n < -0.5 * kLoad);
    CHECK(tyre_force(t, 0, -3 * kDegree, 0, kLoad).lateral_n > 0.5 * kLoad);
    CHECK(tyre_force(t, 0, 0, 2 * kDegree, kLoad).lateral_n < tyre_force(t, 0, 0, 0, kLoad).lateral_n - 50);

    for (double alpha_deg : {-4.0, -1.0, 0.0, 2.5}) {
        for (double gamma_deg : {-2.0, 0.0, 1.0}) {
            const double alpha = alpha_deg * kDegree;
            const double gamma = gamma_deg * kDegree;
            const TyreForce on_the_left = magic_formula(
                t, -0.02, alpha,
                TyreConditions{
                    .load_n = kLoad, .camber_rad = gamma, .speed_m_s = t.longvl, .fitted_on = TyreSide::kLeft});
            const ReferenceForces measured_side = mf52(t, -0.02, -alpha, -gamma, kLoad);

            CHECK(std::abs(on_the_left.lateral_n + measured_side.fy) < 1e-6 * kLoad);
            CHECK(std::abs(on_the_left.longitudinal_n - measured_side.fx) < 1e-6 * kLoad);
        }
    }
}

// Load and camber dependence against the reference: the cornering stiffness rises with the load to its maximum at
// PKY2 times the nominal load (MF 5.2: sin(2 atan(Fz / (PKY2 Fz0))) peaks at Fz = PKY2 Fz0) and falls with camber by
// PKY3 |gamma|; the friction falls with the load (PDX2, PDY2 negative) and with camber squared (PDY3 negative:
// the Continental grips more sideways when leaning, which its file says).
TEST(tyre_load_and_camber_dependence) {
    const TyreCoefficients& t = measured_continental();

    const double at_maximum = cornering_stiffness(t, t.pky2 * t.fnomin, 1, t.longvl);
    for (double share : {0.5, 0.9, 1.1, 1.5}) {
        CHECK(cornering_stiffness(t, share * t.pky2 * t.fnomin, 1, t.longvl) < at_maximum);
    }

    CHECK(std::abs(at_maximum - std::abs(t.pky1) * t.fnomin) < 1e-6 * at_maximum);

    const TyreConditions light{.load_n = 3000, .speed_m_s = t.longvl};
    const TyreConditions heavy{.load_n = 8000, .speed_m_s = t.longvl};
    CHECK(peak_longitudinal_force(t, light) / 3000 > peak_longitudinal_force(t, heavy) / 8000);

    for (double gamma_deg : {-3.0, 2.0}) {
        const double gamma = gamma_deg * kDegree;
        const ReferenceForces upright = mf52(t, 0, 0, 0, 4300);
        const ReferenceForces cambered = mf52(t, 0, 0, gamma, 4300);
        CHECK(std::abs(cambered.cornering_stiffness / upright.cornering_stiffness - (1 - t.pky3 * std::abs(gamma))) <
              1e-12);
        CHECK(cambered.peak_y > upright.peak_y);
        CHECK(std::abs(cambered.peak_x / upright.peak_x - (1 - t.pdx3 * gamma * gamma)) < 1e-12);

        // and the peak longitudinal force carries the same camber factor
        const double ratio =
            peak_longitudinal_force(t, TyreConditions{.load_n = 4300, .camber_rad = gamma, .speed_m_s = t.longvl}) /
            peak_longitudinal_force(t, TyreConditions{.load_n = 4300, .speed_m_s = t.longvl});
        CHECK(std::abs(ratio - (1 - t.pdx3 * gamma * gamma)) < 1e-12);
    }
}

// No load, no force: a wheel in the air passes nothing (and a negative load, which a wheel lifting off never gives,
// is treated as none). A nearly unloaded tyre gives a finite, small force, and so does a tyre at a standstill (the
// speed enters only through the speed gradients, held at zero below).
TEST(tyre_zero_load_and_zero_speed) {
    for (const CatalogueTyre& entry : tyre_catalogue()) {
        const TyreCoefficients& t = *entry.coefficients;

        for (double load : {0.0, -100.0}) {
            const TyreForce none = magic_formula(t, -0.1, 0.05, TyreConditions{.load_n = load});
            CHECK_EQ(none.longitudinal_n, 0.0);
            CHECK_EQ(none.lateral_n, 0.0);
            CHECK_EQ(peak_longitudinal_force(t, TyreConditions{.load_n = load}), 0.0);
        }

        for (double kappa : {-1.0, -0.1, 0.0, 0.3, 5.0}) {
            for (double alpha : {-1.5, -0.1, 0.0, 0.2, 1.5}) {
                const TyreForce light = magic_formula(t, kappa, alpha, TyreConditions{.load_n = 1});
                const TyreForce standing =
                    magic_formula(t, kappa, alpha, TyreConditions{.load_n = 4000, .speed_m_s = 0});
                CHECK(std::isfinite(light.longitudinal_n) && std::isfinite(light.lateral_n));
                CHECK(std::hypot(light.longitudinal_n, light.lateral_n) < 2);
                CHECK(std::isfinite(standing.longitudinal_n) && std::isfinite(standing.lateral_n));
                CHECK(std::hypot(standing.longitudinal_n, standing.lateral_n) < 1.6 * 4000);
            }
        }
    }
}

// The combined-slip weights are the test surface's on every road, at the slips at which the pure curves have used the
// same share of their peaks: the similarity method's normalised slip, sigma = K kappa / (mu F_z) (Pacejka, Tire and
// Vehicle Dynamics, 3rd ed., 4.2). On a road of friction f the peaks scale by f and the stiffnesses by the degressive
// factor 10 f / (1 + 9 f), so the slips scale by s = 10 / (1 + 9 f) against the test surface (the Continental's LMUX,
// LMUY 1, no LMUV): its braking force at a slip angle over its braking force rolling straight there, G_x_alpha, is the
// test surface's at kappa s and tan(alpha) s, to round-off; the side force under braking over the side force at no
// braking likewise. The kappa-induced side force (RVY1..6) is not a weight and takes the raw kappa
// (tyre_slips_are_limited_to_the_valid_range), so it is left out here. At f = 1 the scale is 1 and the published
// formula is unchanged (tyre_forces_follow_the_published_mf52_equations).
TEST(tyre_combined_weights_follow_the_similarity_method) {
    TyreCoefficients t = measured_continental();
    t.rvy1 = t.rvy2 = t.rvy3 = 0;
    constexpr double kLoad = 4300;
    int compared = 0;

    for (double friction : {0.8, 0.4, 0.24, 0.056}) {
        const double scale = 10 / (1 + 9 * friction);
        const TyreConditions road{
            .load_n = kLoad, .friction = friction, .speed_m_s = t.longvl, .fitted_on = t.measured_as};
        const TyreConditions surface{.load_n = kLoad, .speed_m_s = t.longvl, .fitted_on = t.measured_as};

        for (double kappa : {-0.2, -0.05, -0.01, -0.003}) {
            for (double alpha_deg : {0.3, 1.0, 3.0}) {
                const double alpha = alpha_deg * kDegree;
                const double surface_alpha = std::atan(std::tan(alpha) * scale);
                const double road_weight_x = magic_formula(t, kappa, alpha, road).longitudinal_n /
                                             magic_formula(t, kappa, 0, road).longitudinal_n;
                const double surface_weight_x = magic_formula(t, kappa * scale, surface_alpha, surface).longitudinal_n /
                                                magic_formula(t, kappa * scale, 0, surface).longitudinal_n;
                CHECK(std::abs(road_weight_x - surface_weight_x) < 1e-9);

                const double road_weight_y =
                    magic_formula(t, kappa, alpha, road).lateral_n / magic_formula(t, 0, alpha, road).lateral_n;
                const double surface_weight_y = magic_formula(t, kappa * scale, surface_alpha, surface).lateral_n /
                                                magic_formula(t, 0, surface_alpha, surface).lateral_n;
                CHECK(std::abs(road_weight_y - surface_weight_y) < 1e-9);
                compared++;
            }
        }
    }

    CHECK(compared == 48);
}

// A tyre passes no more than its friction in any direction, on any road, beyond what the measured tyre itself does on
// its test surface: over three loads, the braking, driving and locking slips and slip angles to 30 degrees either way,
// the combined force against the friction ellipse of the pure curves' peaks D = mu F_z, (F_x / D_x)^2 + (F_y / D_y)^2
// (Milliken and Milliken, Race Car Vehicle Dynamics, 2.6). On its test surface the measured Continental passes the
// ellipse by up to 4.7 % (braking at 8 % slip and -5 degrees, at 4.3 kN: the fitted combined-slip data, kept as
// they are). On each road down to glare ice (mu 0.07 of the dry road) the excess at a load stays within the test
// surface's at that load (measured 1.046 on the dry road, 1.042 wet, 1.039 on snow, 1.027 on glare ice, against 1.047),
// to 0.5 % for the vertical shifts (ply steer and conicity), which the degressive friction factor scales less than the
// peaks. With the combined-slip weights at the raw slips glare ice reached 1.37.
TEST(tyre_combined_force_stays_within_the_friction_ellipse) {
    const TyreCoefficients& t = measured_continental();

    for (double fz : {1500.0, 4300.0, 9000.0}) {
        double test_surface = 0;

        for (double friction : {1.0, 0.8, 0.4, 0.24, 0.8 * 0.07}) {
            const TyreConditions at{.load_n = fz, .friction = friction, .speed_m_s = 10, .fitted_on = t.measured_as};
            const double peak_x = peak_longitudinal_force(t, at);
            const double peak_y = peak_lateral_force(t, at);
            double worst = 0;

            for (double kappa = -1; kappa <= 1; kappa += 0.005) {
                for (double alpha_deg = -30; alpha_deg <= 30; alpha_deg += 0.25) {
                    const TyreForce force = magic_formula(t, kappa, alpha_deg * kDegree, at);
                    worst = std::max(worst, std::hypot(force.longitudinal_n / peak_x, force.lateral_n / peak_y));
                }
            }

            if (friction == 1) {
                test_surface = worst;
                CHECK(worst > 1 && worst < 1.05);  // the measured excess
            } else {
                CHECK(worst < test_surface + 0.005);
                CHECK(worst > 0.95);  // the sweep reaches the friction
            }
        }
    }
}
