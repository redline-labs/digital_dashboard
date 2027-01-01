// The tyre's transient behaviour: Pacejka's single contact point model (Tire and Vehicle Dynamics, 3rd ed., chapter 7).
// The contact patch hangs from the rim on the carcass's longitudinal and lateral springs, of stiffness C. The force is
// the steady-state formula's at the contact point's own slips s', and the carcass's deflection carries it, F = C u. Per
// direction, with the wheel's slip velocity V_s and its rolling speed |V|,
//
//     ds'/dt = (V_s - |V| s') / sigma(s'),     sigma(s') = (dF/ds')(s') / C:
//
// the fully non-linear form, whose relaxation length sigma is the force curve's local slope over the carcass's
// stiffness. At zero slip it is the measured length sigma0, which fixes C = K0 / sigma0. No reference speed: at rest
// the carcass is a spring that takes the slip velocity. docs/libs/vehicle_dynamics-tyres.md has the derivation, the
// sources and the reasons for each of the rules below.
#pragma once

#include <optional>

#include "vehicle_dynamics/magic_formula.h"

namespace vehicle_dynamics {

// How far the tyre rolls before its force follows a change of slip (m).
struct RelaxationLengths {
    double longitudinal_m = 0;
    double lateral_m = 0;
};

// The measured lengths at zero slip, MF 6.1's sigma_kappa and sigma_alpha (PTX1..3, PTY1..2); both grow with the load.
RelaxationLengths relaxation_lengths(const TyreCoefficients& tyre, double load_n, double camber_rad = 0);

// The floor of the lengths (m), where the slope is 0 or below: past the peak the contact patch slides and its force
// follows the wheel's slip. A length at the floor marks a patch that slides. Short against sigma0 (0.4 to 0.7 m) and
// the contact patch's half length (about 9 cm), and long enough that the slip crosses the peak in steps that resolve
// the slope (at 2 cm a 30 km/h stop at 1 ms leaves its quarter step's course too far).
inline constexpr double kMinRelaxationLength = 0.05;

// The lengths where the force has the local slopes `slopes`.
RelaxationLengths transient_relaxation_lengths(const TyreCoefficients& tyre, const TyreConditions& at,
                                               const TyreSlopes& slopes);

// The carcass's stiffnesses C = K0 / sigma0 (N/m), K0 the zero-slip stiffnesses on the surface and at the speed the
// lengths were measured at (a set without lengths: over kMinRelaxationLength; 0 at no load). Its elastic energy is
// F^2 / 2C per direction.
struct CarcassStiffness {
    double longitudinal_n_per_m = 0;
    double lateral_n_per_m = 0;
};

CarcassStiffness carcass_stiffness(const TyreCoefficients& tyre, const TyreConditions& at);

// The carcass's low-speed damping (N s/m), MF's k_Vlow: what critically damps the carcass's spring with the tyre's
// share of the car's mass on it, 2 sqrt(C F_z / g). Chosen, not measured: no property file gives it.
struct CarcassDamping {
    double longitudinal_n_s_per_m = 0;
    double lateral_n_s_per_m = 0;
};

CarcassDamping carcass_damping(const TyreCoefficients& tyre, const TyreConditions& at, double relaxation_scale);

// How much of it acts at a rolling speed, MF-Tyre's fade: 1/2 (1 + cos(pi |V| / VXLOW)), none from VXLOW up.
double low_speed_damping_share(const TyreCoefficients& tyre, double rolling_m_s);

// The contact point's state from one sub-step to the next.
struct TransientSlips {
    double kappa = 0;
    double tan_alpha = 0;  // against the ISO slip angle's sign
    RelaxationLengths relaxation{};
    // the force the carcass carried at the end of the last sub-step (none before the first)
    std::optional<TyreForce> carried{};
    TyreSlopes slopes{};  // the force's local slopes there
};

// What drives the contact point over a sub-step (m/s): the wheel's slip velocities over the road, omega R - V along its
// plane and the speed across it, negated; and its rolling speed |V|.
struct WheelSlipVelocities {
    double longitudinal_m_s = 0;
    double lateral_m_s = 0;
    double rolling_m_s = 0;
};

// The tyre's force on the wheel, and the part the carcass's spring carries.
struct TransientForce {
    TyreForce force{};
    TyreForce carcass{};
};

// Moves the contact slips with a changed load so that the carcass's deflection stays, by the ratio of the zero-slip
// lengths at the two loads. Exact in the linear range only; hold_carried_force makes it exact near the peak. A sliding
// direction, whose slip is no deflection, keeps its slip.
void carry_deflection(const TyreCoefficients& tyre, TransientSlips& contact, double from_load_n, double to_load_n,
                      double camber_rad);

// The carcass's force after the conditions (load, friction, speed, camber) changed since `contact.carried` was taken.
// The deflection is the state: on the rising part of the curve the contact slips move to those that give the carried
// force at the new conditions, or a changing load would put energy into the carcass. A sliding patch follows its
// friction, its force rising by at most C |V_s| h, what its slide winds into the carcass over the sub-step of `h`
// seconds; past that it grips there. Nothing changes where the slips already give the carried force.
TyreForce hold_carried_force(const TyreCoefficients& tyre, const TyreConditions& at, TransientSlips& contact,
                             const WheelSlipVelocities& wheel, double h, double relaxation_scale);

// One sub-step of h seconds. `relaxation_scale` multiplies the lengths and must be above 0. An unloaded tyre's carcass
// is not deflected and gives no force.
TransientForce transient_tyre(const TyreCoefficients& tyre, TransientSlips& contact, const WheelSlipVelocities& wheel,
                              double h, const TyreConditions& at, double relaxation_scale);

}  // namespace vehicle_dynamics
