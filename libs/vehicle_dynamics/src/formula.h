// The Magic Formula at one tyre's conditions, and the terms its users share. Internal to the library.
#pragma once

#include <cstdint>
#include <optional>

#include "vehicle_dynamics/magic_formula.h"

namespace vehicle_dynamics::internal {

// What the pure and combined forces share: the load, pressure and camber terms and the friction scalings. Names as in
// the book: lambda* is a friction scale, lambda' its degressive form.
struct Operating {
    double fz;
    double fz0;  // the nominal load, scaled
    double dfz;  // the load's relative increment over the nominal
    double dpi;  // the pressure's relative increment over the nominal
    double gamma;
    double mux_scale;  // lambda*_mu_x
    double muy_scale;
    double mux_degressive;  // lambda'_mu_x
    double muy_degressive;
    double kx_speed;  // the speed gradients' factors on the slip and cornering stiffnesses
    double ky_speed;
    // what the combined-slip weights multiply the longitudinal slip and the slip angle's tangent by, 1 at the dataset's
    // own friction (similarity_scale)
    double combined_kappa_scale;
    double combined_alpha_scale;
};

Operating operating(const TyreCoefficients& t, const TyreConditions& at);

// K_y_alpha (negative in ISO axes) and K_x_kappa.
double lateral_stiffness(const TyreCoefficients& t, const Operating& op);
double longitudinal_stiffness(const TyreCoefficients& t, const Operating& op);

// The pure longitudinal force and what the lateral curve takes from it: neither depends on the slip angle.
struct PureLongitudinal {
    double fx0;
    double d_x;        // its peak
    double sliding_x;  // what the tread gives sliding, as a fraction of the peak
};

// The pure lateral curve's factors and shifts, none of which depends on the slip angle.
struct LateralCurve {
    double sv_y;             // the vertical shift kept outside the sine (saturating_zero_slip_shift)
    double zero_slip_shift;  // and the rest of it, through the curve
    double load_shift;       // the horizontal shift's load term, before its scaling LHY
    double camber_shift;     // the camber's horizontal shift
    double c_y;
    double mu_y;
    double d_y;
    double b_y;
    double sliding_y;
};

// What the forces at one operating point and longitudinal slip share whatever the slip angle.
struct SlipTerms {
    double kappa;
    double combined_kappa;  // the slip the combined-slip weights take: on the test surface's scale
    double k_y;             // the cornering stiffness
    PureLongitudinal x;
    LateralCurve y;
    double sv_y_kappa_shape;  // the kappa-induced lateral shift's shape in kappa
    double b_y_kappa_camber;  // B_y_kappa's camber factor
    double e_y_kappa;
    double sh_y_kappa;
    double d_vy_kappa_load;  // D_Vy_kappa without its slip angle factor
};

// The formula at fixed conditions. What does not depend on the slips is worked out once and the terms of the last
// longitudinal slip are kept: the solvers of a sub-step evaluate it many times, often at the same longitudinal slip. A
// tyre fitted on the side it was not measured on is evaluated as a mirror image.
class Formula {
   public:
    // `t` must outlive the object.
    Formula(const TyreCoefficients& t, const TyreConditions& at);

    TyreForce operator()(double kappa, double slip_angle, TyreSlopes* slopes = nullptr);

   private:
    const SlipTerms& slip_terms_at(double kappa);
    TyreForce as_measured(double kappa_in, double slip_angle_in, TyreSlopes* slopes);

    const TyreCoefficients& t_;
    TyreConditions at_;  // as the tyre sees them
    bool mirrored_;
    Operating op_{};
    double k_y_ = 0;
    std::optional<SlipTerms> slip_;
    uint64_t slip_kappa_bits_ = 0;
};

}  // namespace vehicle_dynamics::internal
