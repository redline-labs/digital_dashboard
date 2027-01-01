// Pacejka's Magic Formula: the steady-state longitudinal and lateral forces of MF-Tyre 6.1/6.2 and of the older MF 5.2
// (PAC2002), pure and under combined slip, with what this library adds for roads other than the one a tyre was measured
// on (docs/libs/vehicle_dynamics-tyres.md says what and why).
#pragma once

#include "vehicle_dynamics/tyre_coefficients.h"

namespace vehicle_dynamics {

// What the tyre runs on, besides its slip.
struct TyreConditions {
    double load_n = 0;
    double camber_rad = 0;  // ISO: positive leans the wheel's top to its right
    double friction = 1;    // the road's friction as a multiple of the dataset's (the scaling of mu_x and mu_y)
    // the road's sliding friction as a fraction of the peak: past its peak the force falls no lower (0: what the
    // dataset's own locked wheel gives; a test machine's sandpaper drops further than a road)
    double sliding = 0;
    // the axle's cornering stiffness as a multiple of the tyre's: a compliance in series with the tyre, which keeps its
    // own peak
    double cornering_stiffness_scale = 1;
    double speed_m_s = 0;  // the wheel's speed over the ground
    TyreSide fitted_on = TyreSide::kLeft;
};

// A tyre's force (ISO wheel axes: longitudinal forward, lateral to the left).
struct TyreForce {
    double longitudinal_n = 0;
    double lateral_n = 0;
};

// The combined forces' local slopes at a pair of slips: of the longitudinal force in the longitudinal slip, and of the
// lateral force in the slip angle's tangent (against the slide: positive below the peak, whichever way the tyre
// slides). The axle's compliance is in the lateral slope, as it is in the force. 0 at the curves' peaks, below 0 past
// them.
struct TyreSlopes {
    double longitudinal = 0;  // N per unit of slip
    double lateral = 0;       // N per unit of tan(alpha)
};

// The forces at longitudinal slip kappa = (omega R - v) / |v| and the ISO slip angle (positive when the wheel moves to
// the left of where it points, so the force then pulls to the right); with `slopes`, their local slopes there.
TyreForce magic_formula(const TyreCoefficients& tyre, double kappa, double slip_angle, const TyreConditions& at);
TyreForce magic_formula(const TyreCoefficients& tyre, double kappa, double slip_angle, const TyreConditions& at,
                        TyreSlopes& slopes);

// The cornering stiffness (N/rad, positive) at a load, upright and at zero slip. The speed matters for a tyre with
// speed gradients.
double cornering_stiffness(const TyreCoefficients& tyre, double load_n, double friction = 1, double speed_m_s = 0);

// The slip stiffness (N per unit of longitudinal slip, positive): the pure longitudinal curve's slope at its zero.
double slip_stiffness(const TyreCoefficients& tyre, const TyreConditions& at);

// The largest forces (N, positive) the tyre can pass to the road: the pure-slip curves' peaks D = mu F_z.
double peak_longitudinal_force(const TyreCoefficients& tyre, const TyreConditions& at);
double peak_lateral_force(const TyreCoefficients& tyre, const TyreConditions& at);

}  // namespace vehicle_dynamics
