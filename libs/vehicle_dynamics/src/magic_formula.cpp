// Notation and equation numbers as in Pacejka, Tire and Vehicle Dynamics (3rd ed.), section 4.3.2, the MF 6.1 edition;
// MF 5.2 differs only where noted. No turn slip (all its zeta factors are 1).
#include "vehicle_dynamics/magic_formula.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

#include "formula.h"

namespace vehicle_dynamics {

namespace internal {

namespace {

constexpr double kQuarterTurn = std::numbers::pi / 2;
constexpr double kEpsilon = 1e-6;  // keeps the B factors finite at zero load or friction

// cos(atan(x)), without the two calls.
double cos_atan(double x) {
    return 1 / std::sqrt(1 + x * x);
}

double sign(double x) {
    return x < 0 ? -1 : 1;
}

// A slip angle against the nearer of the wheel's two rolling directions, atan2(-v_across, |v_along|), lies within
// +-pi/2. An angle turned past that (the wheel steered further round while it slides sideways) is the same slide
// against the other rolling direction. Within +-pi/2 the angle is returned to the bit.
double fold_slip_angle(double angle) {
    if (std::abs(angle) <= kQuarterTurn) {
        return angle;
    }

    return std::atan2(std::sin(angle), std::abs(std::cos(angle)));
}

// The formula's angle C atan(B x - E (B x - atan(B x))): the curve D sin of it peaks where it reaches pi/2.
double curve_angle(double x, double b, double c, double e) {
    const double bx = b * x;
    return c * std::atan(bx - e * (bx - std::atan(bx)));
}

// The slip at which the formula peaks (a shape factor C above 1 gets there): B x - E (B x - atan(B x)) = tan(pi / 2C),
// by Newton's method in u = B x (the left side rises with u for E below 1).
double peak_slip(double b, double c, double e) {
    constexpr int kIterations = 6;
    const double target = std::tan(std::numbers::pi / (2 * c));
    double u = target;
    for (int i = 0; i < kIterations; i++) {
        const double value = u - e * (u - std::atan(u)) - target;
        const double slope = 1 - e * (1 - 1 / (1 + u * u));
        u -= value / slope;
    }

    return u / (b + kEpsilon);
}

// The formula itself, D sin(angle), with this library's floor past the peak: `sliding`, a fraction of D. A shape factor
// C well above 1 (the Continental's PCY1 is 2.23) takes the formula's own fall-off far below any tyre's sliding
// friction once the slip runs past the measured range, which a low-friction road reaches at a few degrees.
// With `to_lock` (a road's longitudinal curve) the floor falls linearly in the slip from the peak to `sliding` at a
// locked wheel, as Burckhardt's asphalt curves do.
double curve(double x, double b, double c, double d, double e, double sliding, bool to_lock) {
    constexpr double kLatestPeak = 0.5;
    const double angle = curve_angle(x, b, c, e);
    if (std::abs(angle) <= kQuarterTurn) {
        return d * std::sin(angle);
    }

    double floor = sliding;
    if (to_lock) {
        const double peak = std::min(peak_slip(b, c, e), kLatestPeak);
        floor = std::max(sliding, 1 - (1 - sliding) * (std::abs(x) - peak) / (1 - peak));
    }

    return d * sign(angle) * std::max(std::abs(std::sin(angle)), std::min(1.0, floor));
}

// A combined-slip weight: cos(C atan(B x - E (B x - atan(B x)))), shifted by sh and normalised to 1 at zero slip of the
// other direction. Floored at 0 by this library: with a fitted C above 1 (the Continental's RCY1 is 1.12) the cosine
// turns negative at slips beyond the measured ones, and a locked wheel would push sideways against its slip angle.
double weight(double x, double sh, double b, double c, double e) {
    auto shape = [&](double at) { return std::cos(curve_angle(at, b, c, e)); };
    return std::max(0.0, shape(x + sh) / shape(sh));
}

// The degressive friction factor of MF 6.1: lambda' = A lambda / (1 + (A - 1) lambda).
constexpr double kDegressiveA = 10;

double degressive(double friction_scale) {
    return kDegressiveA * friction_scale / (1 + (kDegressiveA - 1) * friction_scale);
}

// The pure curve's peak over its stiffness at a friction scale: lambda* / lambda', finite at 0.
double peak_over_stiffness(double friction_scale) {
    return (1 + (kDegressiveA - 1) * friction_scale) / kDegressiveA;
}

// The factor that maps a slip on this road to the slip on the dataset's test surface at which the pure curve has used
// the same share of its peak: the similarity method's normalised slip K kappa / (mu F_z) (section 4.2), relative to the
// test surface. The formula scales a road's friction into the peaks and, degressively, into the stiffnesses, but leaves
// the combined-slip weights functions of the raw slips, which barely act where a low-friction road's forces already
// saturate. Exactly 1 at the dataset's own friction.
double similarity_scale(double base_scale, double friction_scale) {
    return peak_over_stiffness(base_scale) / peak_over_stiffness(friction_scale);
}

// A zero-slip force (a vertical shift S_V) split into what stays outside the sine and what goes through the curve.
struct ZeroSlipShift {
    double vertical;    // added to the curve's force, as MF's S_V is
    double horizontal;  // added to the curve's slip, as MF's S_H is
};

// This library's extension of MF 6.1: the zero-slip forces saturate with the friction. The published formula adds S_Vx
// (4.E18), conicity's S_Vy and the camber's S_Vyg (4.E28, 4.E29) outside the sine with the degressive lambda'. They
// come from the tread's deflection in the adhesion region, so at small slip that is right, but physically none can
// exceed mu F_z, and their ratio to the peak grows to about 8 on glare ice. Only S_V / s stays outside, the same share
// of the peak on every road as on the test surface (s = similarity_scale); the rest becomes a horizontal shift by the
// curve's slope B C D, so the force and stiffness at zero slip are still the published ones to first order. At the
// dataset's own friction s is exactly 1 and the formula is the published one to the bit.
// The camber's horizontal shift (its stiffness K_yg0, which has no friction factor in the formula) is left alone: a
// cambered tyre on ice still passes its friction ellipse by more than it does on the test surface.
ZeroSlipShift saturating_zero_slip_shift(double vertical_shift, double curve_slope, double slip_scale) {
    if (slip_scale == 1) {
        return {.vertical = vertical_shift, .horizontal = 0};
    }

    const double kept = vertical_shift / slip_scale;
    const double moved = vertical_shift - kept;
    return {.vertical = kept, .horizontal = moved == 0 ? 0.0 : moved / curve_slope};
}

// A speed gradient's factor: linear in the speed away from the measurement's, and never negative.
double speed_gradient(double gradient_per_m_s, const TyreCoefficients& t, const TyreConditions& at) {
    return std::max(0.0, 1 + gradient_per_m_s * (std::abs(at.speed_m_s) - t.longvl));
}

double longitudinal_friction(const TyreCoefficients& t, const Operating& op) {
    return (t.pdx1 + t.pdx2 * op.dfz) * (1 + t.ppx3 * op.dpi + t.ppx4 * op.dpi * op.dpi) *
           (1 - t.pdx3 * op.gamma * op.gamma) * op.mux_scale;
}

double lateral_friction(const TyreCoefficients& t, const Operating& op) {
    return (t.pdy1 + t.pdy2 * op.dfz) * (1 + t.ppy3 * op.dpi + t.ppy4 * op.dpi * op.dpi) *
           (1 - t.pdy3 * op.gamma * op.gamma) * op.muy_scale;
}

PureLongitudinal pure_longitudinal(const TyreCoefficients& t, const Operating& op, double kappa, double sliding) {
    const double fz = op.fz;
    const double dfz = op.dfz;

    const double c_x = t.pcx1 * t.lcx;
    const double d_x = longitudinal_friction(t, op) * fz;
    const double b_x = longitudinal_stiffness(t, op) / (c_x * d_x + kEpsilon);
    const ZeroSlipShift zero_slip = saturating_zero_slip_shift(fz * (t.pvx1 + t.pvx2 * dfz) * t.lvx * op.mux_degressive,
                                                               b_x * c_x * d_x, op.combined_kappa_scale);
    double kappa_x = kappa + (t.phx1 + t.phx2 * dfz) * t.lhx;
    kappa_x += zero_slip.horizontal;
    const double curvature = t.pex1 + t.pex2 * dfz + t.pex3 * dfz * dfz;
    const double e_x = std::min(1.0, curvature * (1 - t.pex4 * sign(kappa_x)) * t.lex);

    // What the tread gives sliding: the locked wheel's force (kappa -1), which the dataset measures, or the road's own
    // sliding fraction if higher. Sliding friction has no direction, so it floors the lateral curve too.
    const double locked_kappa = kappa_x - kappa - 1;
    const double braking_e = std::min(1.0, curvature * (1 + t.pex4) * t.lex);
    const double locked_angle = curve_angle(locked_kappa, b_x, c_x, braking_e);
    const double locked = std::abs(locked_angle) > kQuarterTurn ? std::abs(std::sin(locked_angle)) : 1.0;
    const double sliding_x = std::min(1.0, std::max(locked, sliding));

    // a set fitted to a road (its sliding fraction given) falls past the peak as a road's curve does
    const double fx0 = curve(kappa_x, b_x, c_x, d_x, e_x, sliding_x, sliding > 0) + zero_slip.vertical;
    return {.fx0 = fx0, .d_x = d_x, .sliding_x = sliding_x};
}

// The camber shifts the curve sideways and up; MF 5.2 shifts it by PHY3 alone. k_y is the cornering stiffness.
LateralCurve lateral_curve(const TyreCoefficients& t, const Operating& op, double k_y, const PureLongitudinal& x) {
    const double fz = op.fz;
    const double dfz = op.dfz;
    const double gamma = op.gamma;

    const double sv_y_camber = fz * (t.pvy3 + t.pvy4 * dfz) * gamma * t.lkyc * op.muy_degressive;
    const double sv_y = fz * (t.pvy1 + t.pvy2 * dfz) * t.lvy * op.muy_degressive + sv_y_camber;
    const double camber_shift =
        t.model == TyreModel::kMf61
            ? (fz * (t.pky6 + t.pky7 * dfz) * (1 + t.ppy5 * op.dpi) * t.lkyc * gamma - sv_y_camber) /
                  (k_y + sign(k_y) * kEpsilon)
            : t.phy3 * gamma;
    const double c_y = t.pcy1 * t.lcy;
    const double mu_y = lateral_friction(t, op);
    const double d_y = mu_y * fz;
    const double b_y = k_y / (c_y * d_y + kEpsilon);
    const ZeroSlipShift zero_slip = saturating_zero_slip_shift(sv_y, b_y * c_y * d_y, op.combined_alpha_scale);

    return {.sv_y = zero_slip.vertical,
            .zero_slip_shift = zero_slip.horizontal,
            .load_shift = t.phy1 + t.phy2 * dfz,
            .camber_shift = camber_shift,
            .c_y = c_y,
            .mu_y = mu_y,
            .d_y = d_y,
            .b_y = b_y,
            .sliding_y = std::min(1.0, x.sliding_x * x.d_x / (d_y + kEpsilon))};
}

// The lateral force at pure slip angle (tan_alpha its tangent).
double pure_lateral(const TyreCoefficients& t, const Operating& op, const LateralCurve& y, double tan_alpha) {
    const double gamma = op.gamma;
    double alpha_y = tan_alpha + y.load_shift * t.lhy + y.camber_shift;
    alpha_y += y.zero_slip_shift;
    const double e_y =
        std::min(1.0, (t.pey1 + t.pey2 * op.dfz) *
                          (1 + t.pey5 * gamma * gamma - (t.pey3 + t.pey4 * gamma) * sign(alpha_y)) * t.ley);
    return curve(alpha_y, y.b_y, y.c_y, y.d_y, e_y, y.sliding_y, false) + y.sv_y;
}

SlipTerms slip_terms(const TyreCoefficients& t, const Operating& op, double k_y, double kappa, double sliding) {
    const PureLongitudinal x = pure_longitudinal(t, op, kappa, sliding);
    const LateralCurve y = lateral_curve(t, op, k_y, x);
    const double gamma = op.gamma;

    return {.kappa = kappa,
            .combined_kappa = kappa * op.combined_kappa_scale,
            .k_y = k_y,
            .x = x,
            .y = y,
            // at the raw slip: a fitted shift whose amplitude is already the friction's, not a saturation that the
            // similarity method maps
            .sv_y_kappa_shape = std::sin(t.rvy5 * std::atan(t.rvy6 * kappa)),
            .b_y_kappa_camber = t.rby1 + t.rby4 * gamma * gamma,
            .e_y_kappa = std::min(1.0, t.rey1 + t.rey2 * op.dfz),
            .sh_y_kappa = t.rhy1 + t.rhy2 * op.dfz,
            .d_vy_kappa_load = y.mu_y * op.fz * (t.rvy1 + t.rvy2 * op.dfz + t.rvy3 * gamma)};
}

// The tyre's own lateral force at its own slip angle: it falls away with the longitudinal slip, which also pulls the
// tyre sideways a little (S_Vyk).
double tyre_lateral(const TyreCoefficients& t, const Operating& op, const SlipTerms& slip, double tan_alpha) {
    const double fy0 = pure_lateral(t, op, slip.y, tan_alpha);
    const double combined_tan_alpha = tan_alpha * op.combined_alpha_scale;
    const double b_y_kappa = slip.b_y_kappa_camber * cos_atan(t.rby2 * (combined_tan_alpha - t.rby3)) * t.lyka;
    const double g_y_kappa = weight(slip.combined_kappa, slip.sh_y_kappa, b_y_kappa, t.rcy1, slip.e_y_kappa);
    const double d_vy_kappa = slip.d_vy_kappa_load * cos_atan(t.rvy4 * combined_tan_alpha);
    return g_y_kappa * fy0 + d_vy_kappa * slip.sv_y_kappa_shape * t.lvyka;
}

// The pure longitudinal force weighted by the slip angle.
double tyre_longitudinal(const TyreCoefficients& t, const Operating& op, double fx0, double combined_kappa,
                         double tan_alpha) {
    const double gamma = op.gamma;
    const double combined_tan_alpha = tan_alpha * op.combined_alpha_scale;
    const double b_x_alpha = (t.rbx1 + t.rbx3 * gamma * gamma) * cos_atan(t.rbx2 * combined_kappa) * t.lxal;
    const double e_x_alpha = std::min(1.0, t.rex1 + t.rex2 * op.dfz);
    return weight(combined_tan_alpha, t.rhx1, b_x_alpha, t.rcx1, e_x_alpha) * fx0;
}

// Where the tyre runs under the axle's compliance: its own slip angle, and the steer (rad) per N of side force.
struct TyreAngle {
    double angle;
    double compliance;
};

// The axle's cornering stiffness scale is a compliance in series with the tyre: the side force steers the wheel by
// (1/scale - 1) Fy / K_y, so the tyre runs at alpha_tyre = alpha + (1/scale - 1) Fy(alpha_tyre) / |K_y| (ISO: Fy
// against the slip angle). Scaling K_y instead would move the tyre's peak. Iterated from the linear tyre's answer,
// which converges for scales between 0.5 and 2 (each step shrinks the error by |1/scale - 1| or less); two steps leave
// the side force within 0.07 % of the load for 0.82 and 1.30. Each angle is folded back: past 90 degrees of a slide the
// tangent changes sign, and the tyre would push along its slide.
TyreAngle angle_under_compliance(const TyreCoefficients& t, const Operating& op, const SlipTerms& slip, double scale,
                                 double slip_angle) {
    if (scale == 1) {
        return {.angle = slip_angle, .compliance = 0};
    }

    constexpr int kIterations = 2;
    const double compliance = (1 / scale - 1) / (std::abs(slip.k_y) + kEpsilon);
    double angle = fold_slip_angle(scale * slip_angle);
    for (int i = 0; i < kIterations; i++) {
        angle = fold_slip_angle(slip_angle + compliance * tyre_lateral(t, op, slip, std::tan(angle)));
    }

    return {.angle = angle, .compliance = compliance};
}

// The step of the slopes' forward differences, in the longitudinal slip and in the slip angle's tangent: small against
// the slips the curves peak at (about 0.015 on glare ice), large against the forces' round-off.
constexpr double kSlopeStep = 1e-4;

// Forward differences away from zero slip (the side the tyre saturates on). The longitudinal slope at the slip angle
// the tyre runs at, held. The lateral one through the compliance: with alpha_tyre = alpha + c Fy(alpha_tyre),
// dFy / dtan(alpha) = f' cos^2(alpha) / (cos^2(alpha_tyre) - c f'), f' the tyre's own slope in tan(alpha_tyre); where
// that denominator is not positive the axle is past its peak: slope 0.
TyreSlopes tyre_slopes(const TyreCoefficients& t, const Operating& op, const SlipTerms& slip, double sliding,
                       double slip_angle, const TyreAngle& tyre, const TyreForce& force) {
    const double tan_tyre = std::tan(tyre.angle);
    const double dk = slip.kappa < 0 ? -kSlopeStep : kSlopeStep;
    const double kappa = slip.kappa + dk;
    const double fx = tyre_longitudinal(t, op, pure_longitudinal(t, op, kappa, sliding).fx0,
                                        kappa * op.combined_kappa_scale, tan_tyre);
    const double dt = tan_tyre < 0 ? -kSlopeStep : kSlopeStep;
    const double tyre_slope = (tyre_lateral(t, op, slip, tan_tyre + dt) - force.lateral_n) / dt;
    const double cos_alpha = std::cos(slip_angle);
    const double cos_tyre = std::cos(tyre.angle);
    const double denominator = cos_tyre * cos_tyre - tyre.compliance * tyre_slope;
    return {.longitudinal = (fx - force.longitudinal_n) / dk,
            .lateral = denominator > 0 ? -tyre_slope * cos_alpha * cos_alpha / denominator : 0};
}

}  // namespace

Operating operating(const TyreCoefficients& t, const TyreConditions& at) {
    const double fz0 = t.fnomin * t.lfzo;
    const double speed_factor = 1 + t.lmuv * std::abs(at.speed_m_s) / t.longvl;
    const bool mf61 = t.model == TyreModel::kMf61;
    Operating op{};
    op.fz = at.load_n;
    op.fz0 = fz0;
    op.dfz = (at.load_n - fz0) / fz0;
    // MF 5.2 has no pressure terms, whatever coefficients the set holds, and takes the camber itself, not its sine
    op.dpi = mf61 && t.nompres > 0 ? (t.inflpres - t.nompres) / t.nompres : 0;
    op.gamma = mf61 ? std::sin(at.camber_rad) : at.camber_rad;
    op.mux_scale = t.lmux * at.friction / speed_factor;
    op.muy_scale = t.lmuy * at.friction / speed_factor;
    op.kx_speed = speed_gradient(t.lkxspeedgrad, t, at);
    op.ky_speed = speed_gradient(t.lkyspeedgrad, t, at);
    op.mux_degressive = degressive(op.mux_scale);
    op.muy_degressive = degressive(op.muy_scale);
    op.combined_kappa_scale = similarity_scale(t.lmux / speed_factor, op.mux_scale);
    op.combined_alpha_scale = similarity_scale(t.lmuy / speed_factor, op.muy_scale);
    // the friction's speed gradients come after the degressive factors: the stiffnesses have speed gradients of their
    // own
    op.mux_scale *= speed_gradient(t.lmuxspeedgrad, t, at);
    op.muy_scale *= speed_gradient(t.lmuyspeedgrad, t, at);
    return op;
}

// Both stiffnesses take the road's friction by the degressive factor, which the published formula applies to its
// vertical shifts only: measured low-friction tyres keep about 0.6 (snow) and 0.5 (ice) of the dry stiffness.
double lateral_stiffness(const TyreCoefficients& t, const Operating& op) {
    const double load_shape = std::sin(
        t.pky4 * std::atan(op.fz / ((t.pky2 + t.pky5 * op.gamma * op.gamma) * (1 + t.ppy2 * op.dpi) * op.fz0)));
    return t.pky1 * op.fz0 * (1 + t.ppy1 * op.dpi) * (1 - t.pky3 * std::abs(op.gamma)) * load_shape * t.lky *
           op.ky_speed * op.muy_degressive;
}

double longitudinal_stiffness(const TyreCoefficients& t, const Operating& op) {
    const double dfz = op.dfz;
    const double dpi = op.dpi;
    return op.fz * (t.pkx1 + t.pkx2 * dfz) * std::exp(t.pkx3 * dfz) * (1 + t.ppx1 * dpi + t.ppx2 * dpi * dpi) * t.lkx *
           op.kx_speed * op.mux_degressive;
}

Formula::Formula(const TyreCoefficients& t, const TyreConditions& at)
    : t_(t), at_(at), mirrored_(at.fitted_on != t.measured_as) {
    if (mirrored_) {
        at_.camber_rad = -at.camber_rad;
    }
    if (at_.load_n > 0) {
        op_ = operating(t, at_);
        k_y_ = lateral_stiffness(t, op_);
    }
}

TyreForce Formula::operator()(double kappa, double slip_angle, TyreSlopes* slopes) {
    if (!mirrored_) {
        return as_measured(kappa, slip_angle, slopes);
    }

    // (the slopes, taken against the slide, are the same either way round)
    const TyreForce force = as_measured(kappa, -slip_angle, slopes);
    return {.longitudinal_n = force.longitudinal_n, .lateral_n = -force.lateral_n};
}

// (keyed on the slip's bits: -0 and +0 each have terms of their own)
const SlipTerms& Formula::slip_terms_at(double kappa) {
    if (!slip_ || std::bit_cast<uint64_t>(kappa) != slip_kappa_bits_) {
        slip_ = slip_terms(t_, op_, k_y_, kappa, at_.sliding);
        slip_kappa_bits_ = std::bit_cast<uint64_t>(kappa);
    }

    return *slip_;
}

// The slips are first limited to KPUMIN..KPUMAX and ALPMIN..ALPMAX, as MF-Tyre limits its inputs: past them a fitted
// term has no data behind it (the Continental's kappa-induced side force is linear in kappa, and reached three times
// the tyre's peak at kappa 41, a wheel spinning while its car crawled sideways).
TyreForce Formula::as_measured(double kappa_in, double slip_angle_in, TyreSlopes* slopes) {
    if (at_.load_n <= 0) {
        if (slopes) {
            *slopes = {};
        }

        return {};
    }

    const SlipTerms& slip = slip_terms_at(std::clamp(kappa_in, t_.kpumin, t_.kpumax));
    const double slip_angle = std::clamp(slip_angle_in, t_.alpmin, t_.alpmax);
    const TyreAngle tyre = angle_under_compliance(t_, op_, slip, at_.cornering_stiffness_scale, slip_angle);
    const double tan_tyre = std::tan(tyre.angle);
    const TyreForce force{.longitudinal_n = tyre_longitudinal(t_, op_, slip.x.fx0, slip.combined_kappa, tan_tyre),
                          .lateral_n = tyre_lateral(t_, op_, slip, tan_tyre)};
    if (slopes) {
        *slopes = tyre_slopes(t_, op_, slip, at_.sliding, slip_angle, tyre, force);
    }

    return force;
}

}  // namespace internal

using internal::Formula;
using internal::operating;

TyreForce magic_formula(const TyreCoefficients& tyre, double kappa, double slip_angle, const TyreConditions& at) {
    return Formula(tyre, at)(kappa, slip_angle);
}

TyreForce magic_formula(const TyreCoefficients& tyre, double kappa, double slip_angle, const TyreConditions& at,
                        TyreSlopes& slopes) {
    return Formula(tyre, at)(kappa, slip_angle, &slopes);
}

double cornering_stiffness(const TyreCoefficients& tyre, double load_n, double friction, double speed_m_s) {
    const TyreConditions at{.load_n = load_n, .friction = friction, .speed_m_s = speed_m_s};
    return std::abs(internal::lateral_stiffness(tyre, operating(tyre, at)));
}

double slip_stiffness(const TyreCoefficients& tyre, const TyreConditions& at) {
    return at.load_n > 0 ? std::abs(internal::longitudinal_stiffness(tyre, operating(tyre, at))) : 0;
}

double peak_longitudinal_force(const TyreCoefficients& tyre, const TyreConditions& at) {
    return at.load_n > 0 ? std::abs(internal::longitudinal_friction(tyre, operating(tyre, at)) * at.load_n) : 0;
}

double peak_lateral_force(const TyreCoefficients& tyre, const TyreConditions& at) {
    return at.load_n > 0 ? std::abs(internal::lateral_friction(tyre, operating(tyre, at)) * at.load_n) : 0;
}

}  // namespace vehicle_dynamics
