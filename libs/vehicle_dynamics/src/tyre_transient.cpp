#include "vehicle_dynamics/tyre_transient.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "contact_slips.h"
#include "formula.h"
#include "vehicle_dynamics/constants.h"

namespace vehicle_dynamics {

using internal::ContactSlips;
using internal::force_at;
using internal::Formula;
using internal::rising;

RelaxationLengths relaxation_lengths(const TyreCoefficients& t, double load_n, double camber_rad) {
    if (load_n <= 0) {
        return {};
    }

    const double fz0 = t.fnomin * t.lfzo;
    const double dfz = (load_n - fz0) / fz0;
    const double gamma = t.model == TyreModel::kMf61 ? std::sin(camber_rad) : camber_rad;
    const double longitudinal =
        load_n * (t.ptx1 + t.ptx2 * dfz) * std::exp(-t.ptx3 * dfz) * t.unloaded_radius / fz0 * t.lsgkp;
    const double lateral = t.pty1 * std::sin(2 * std::atan(load_n / (t.pty2 * fz0))) * (1 - t.pky3 * std::abs(gamma)) *
                           t.unloaded_radius * t.lfzo * t.lsgal;
    return {.longitudinal_m = std::max(0.0, longitudinal), .lateral_m = std::max(0.0, lateral)};
}

namespace {

// The zero-slip stiffnesses where the relaxation lengths were measured: the dataset's own surface, at LONGVL. The
// axle's compliance is in them as it is in the local slopes.
TyreSlopes reference_stiffnesses(const TyreCoefficients& t, const TyreConditions& at) {
    TyreConditions reference = at;
    reference.friction = 1;
    reference.speed_m_s = t.longvl;
    const internal::Operating op = internal::operating(t, reference);
    return {.longitudinal = std::abs(internal::longitudinal_stiffness(t, op)),
            .lateral = std::abs(internal::lateral_stiffness(t, op)) * at.cornering_stiffness_scale};
}

// The measured lengths, or the floor's for a set that gives none: every loaded tyre has a carcass.
RelaxationLengths carcass_lengths(const TyreCoefficients& t, double load_n, double camber_rad) {
    const RelaxationLengths measured = relaxation_lengths(t, load_n, camber_rad);
    return {.longitudinal_m = measured.longitudinal_m > 0 ? measured.longitudinal_m : kMinRelaxationLength,
            .lateral_m = measured.lateral_m > 0 ? measured.lateral_m : kMinRelaxationLength};
}

}  // namespace

CarcassStiffness carcass_stiffness(const TyreCoefficients& t, const TyreConditions& at) {
    if (!(at.load_n > 0)) {
        return {};
    }

    const RelaxationLengths lengths = carcass_lengths(t, at.load_n, at.camber_rad);
    const TyreSlopes k0 = reference_stiffnesses(t, at);
    return {.longitudinal_n_per_m = k0.longitudinal / lengths.longitudinal_m,
            .lateral_n_per_m = k0.lateral / lengths.lateral_m};
}

RelaxationLengths transient_relaxation_lengths(const TyreCoefficients& t, const TyreConditions& at,
                                               const TyreSlopes& slopes) {
    if (!(at.load_n > 0)) {
        return {};
    }

    // sigma = slope / C = sigma0 slope / K0
    const RelaxationLengths measured = carcass_lengths(t, at.load_n, at.camber_rad);
    const TyreSlopes k0 = reference_stiffnesses(t, at);
    auto length = [](double measured_m, double slope, double stiffness) {
        return stiffness > 0 ? std::max(measured_m * slope / stiffness, std::min(kMinRelaxationLength, measured_m))
                             : measured_m;
    };

    return {.longitudinal_m = length(measured.longitudinal_m, slopes.longitudinal, k0.longitudinal),
            .lateral_m = length(measured.lateral_m, slopes.lateral, k0.lateral)};
}

double low_speed_damping_share(const TyreCoefficients& t, double rolling_m_s) {
    const double speed = std::abs(rolling_m_s);
    return speed < t.vxlow ? 0.5 * (1 + std::cos(std::numbers::pi * speed / t.vxlow)) : 0;
}

CarcassDamping carcass_damping(const TyreCoefficients& t, const TyreConditions& at, double relaxation_scale) {
    const CarcassStiffness c = carcass_stiffness(t, at);
    const double mass_kg = std::max(0.0, at.load_n) / kStandardGravity;
    return {.longitudinal_n_s_per_m = 2 * std::sqrt(c.longitudinal_n_per_m / relaxation_scale * mass_kg),
            .lateral_n_s_per_m = 2 * std::sqrt(c.lateral_n_per_m / relaxation_scale * mass_kg)};
}

void carry_deflection(const TyreCoefficients& t, TransientSlips& contact, double from_load_n, double to_load_n,
                      double camber_rad) {
    if (!(from_load_n > 0 && to_load_n > 0) || from_load_n == to_load_n) {
        return;
    }

    const RelaxationLengths from = relaxation_lengths(t, from_load_n, camber_rad);
    const RelaxationLengths to = relaxation_lengths(t, to_load_n, camber_rad);
    if (from.longitudinal_m > 0 && to.longitudinal_m > 0 && contact.relaxation.longitudinal_m > kMinRelaxationLength) {
        contact.kappa *= from.longitudinal_m / to.longitudinal_m;
    }
    if (from.lateral_m > 0 && to.lateral_m > 0 && contact.relaxation.lateral_m > kMinRelaxationLength) {
        contact.tan_alpha *= from.lateral_m / to.lateral_m;
    }
}

namespace {

double size(const TyreForce& force) {
    return std::hypot(force.longitudinal_n, force.lateral_n);
}

bool same_force(const TyreForce& a, const TyreForce& b) {
    return std::hypot(a.longitudinal_n - b.longitudinal_n, a.lateral_n - b.lateral_n) <= 1e-10 * size(b) + 1e-7;
}

// A tyre over one sub-step: what the steps below share. The formula is the one evaluator of the sub-step, so that its
// kept terms serve them all.
class TransientStep {
   public:
    TransientStep(const TyreCoefficients& tyre, const TyreConditions& at, TransientSlips& contact,
                  const WheelSlipVelocities& wheel, double h, double relaxation_scale)
        : t_(tyre),
          at_(at),
          contact_(contact),
          wheel_(wheel),
          h_(h),
          relaxation_scale_(relaxation_scale),
          formula_(tyre, at) {
    }

    TyreForce hold_carried_force();
    TransientForce run();

   private:
    // Which directions' contact slips are a sliding patch's.
    struct Sliding {
        bool kappa;
        bool tan_alpha;
    };

    ContactSlips slips() const {
        return {.kappa = contact_.kappa, .tan_alpha = contact_.tan_alpha};
    }

    TyreForce force_here(TyreSlopes* slopes = nullptr) {
        return force_at(formula_, slips(), slopes);
    }

    void move_to(const ContactSlips& slips) {
        contact_.kappa = slips.kappa;
        contact_.tan_alpha = slips.tan_alpha;
    }

    void take_slopes(const TyreSlopes& slopes) {
        contact_.relaxation = transient_relaxation_lengths(t_, at_, slopes);
        contact_.slopes = slopes;
    }

    Sliding sliding() const;
    bool turns_against(const Sliding& sliding) const;
    std::optional<ContactSlips> gripping_at_carried(const TyreForce& now);
    std::optional<ContactSlips> sliding_regains_grip(const TyreForce& now);
    TyreForce stick();
    double relaxed(double slip, double slip_velocity, double length_m, double rate_speed) const;
    void relax_slips(const Sliding& sliding);
    TyreForce take_spring_step(const ContactSlips& start, const TyreForce& start_force, TyreForce relaxed_force,
                               TyreSlopes& slopes);
    TyreForce damped(const TyreForce& carcass, double share);

    const TyreCoefficients& t_;
    const TyreConditions& at_;
    TransientSlips& contact_;
    const WheelSlipVelocities& wheel_;
    double h_;
    double relaxation_scale_;
    Formula formula_;
};

TransientStep::Sliding TransientStep::sliding() const {
    auto slides = [](double length_m) { return length_m > 0 && length_m <= kMinRelaxationLength; };
    return {.kappa = slides(contact_.relaxation.longitudinal_m), .tan_alpha = slides(contact_.relaxation.lateral_m)};
}

// A gripping patch's slips at the carried force; empty where the rising part no longer reaches it.
std::optional<ContactSlips> TransientStep::gripping_at_carried(const TyreForce& now) {
    return slips_for_force(formula_, slips(), now, *contact_.carried, contact_.slopes);
}

// A sliding patch whose friction rose faster than its slide winds the carcass up grips at the force it could wind to;
// empty while it only follows its friction.
std::optional<ContactSlips> TransientStep::sliding_regains_grip(const TyreForce& now) {
    const TyreForce& carried = *contact_.carried;
    const double now_n = size(now);
    const double carried_n = size(carried);
    const CarcassStiffness c = carcass_stiffness(t_, at_);
    const double winding_n = std::min(c.longitudinal_n_per_m, c.lateral_n_per_m) / relaxation_scale_ *
                             std::hypot(wheel_.longitudinal_m_s, wheel_.lateral_m_s) * h_;
    if (now_n <= carried_n + winding_n) {
        return std::nullopt;
    }

    const double share = winding_n / (now_n - carried_n);
    const TyreForce target{
        .longitudinal_n = carried.longitudinal_n + share * (now.longitudinal_n - carried.longitudinal_n),
        .lateral_n = carried.lateral_n + share * (now.lateral_n - carried.lateral_n)};
    return sticking_slips(formula_, slips(), target);
}

TyreForce TransientStep::hold_carried_force() {
    const TyreForce now = force_here();
    if (!contact_.carried || same_force(now, *contact_.carried)) {
        return now;
    }

    const bool slides = contact_.relaxation.longitudinal_m <= kMinRelaxationLength ||
                        contact_.relaxation.lateral_m <= kMinRelaxationLength;
    const std::optional<ContactSlips> held = slides ? sliding_regains_grip(now) : gripping_at_carried(now);
    if (!held) {
        return now;
    }

    // off the rising part the change is not one the carcass's spring takes: the patch slides at its friction
    TyreSlopes slopes;
    const TyreForce force = force_at(formula_, *held, &slopes);
    if (!rising(slopes)) {
        return now;
    }

    move_to(*held);
    take_slopes(slopes);
    return force;
}

// The slip velocity and the sliding contact slips more than 90 degrees apart.
bool TransientStep::turns_against(const Sliding& sliding) const {
    return (sliding.kappa ? contact_.kappa * wheel_.longitudinal_m_s : 0) +
               (sliding.tan_alpha ? contact_.tan_alpha * wheel_.lateral_m_s : 0) <
           0;
}

// A patch whose slide turned sticks: both contact slips restart together on the rising part of the curve, at the force
// the carcass carried (not the sliding force at the load as it now is, which would wind the carcass up with every rise
// of a rocking load), so that the deflection and its energy go on unbroken.
TyreForce TransientStep::stick() {
    const TyreForce held = contact_.carried ? *contact_.carried : force_here();
    move_to(sticking_slips(formula_, slips(), held));
    TyreSlopes slopes;
    const TyreForce force = force_here(&slopes);
    take_slopes(slopes);
    return force;
}

// ds'/dt = (V_s - |V| s') / sigma integrated exactly for a length held over the sub-step:
// s' + (V_s - |V| s') h / sigma (1 - exp(-z)) / z, z = |V| h / sigma.
double TransientStep::relaxed(double slip, double slip_velocity, double length_m, double rate_speed) const {
    const double length = length_m * relaxation_scale_;
    const double z = rate_speed * h_ / length;
    const double share = z > 0 ? -std::expm1(-z) / z : 1.0;
    return slip + (slip_velocity - rate_speed * slip) * h_ / length * share;
}

// A patch sliding more than 45 degrees sideways follows its slip velocity over the distance it slides across as well as
// the one it rolls: as the rolling vanishes under a sideways slide the slip's own target V_s / |V| goes to infinity,
// and slips that lag its turns would push a car spinning on locked wheels along.
void TransientStep::relax_slips(const Sliding& sliding) {
    const double speed = std::abs(wheel_.rolling_m_s);
    const double sliding_speed = std::max(speed, std::abs(wheel_.lateral_m_s));
    const double kappa = relaxed(contact_.kappa, wheel_.longitudinal_m_s, contact_.relaxation.longitudinal_m,
                                 sliding.kappa ? sliding_speed : speed);
    contact_.kappa = std::clamp(kappa, t_.kpumin, t_.kpumax);
    contact_.tan_alpha = relaxed(contact_.tan_alpha, wheel_.lateral_m_s, contact_.relaxation.lateral_m,
                                 sliding.tan_alpha ? sliding_speed : speed);
}

// A gripping patch takes the step on its carcass's force, not on its slips: per direction the force moves by C sigma
// times the slip's step, C (V_s - |V| s') h whatever the length, and the slips are those that give that force, both
// components together. That is the generalised relaxation lengths' whole matrix, cross terms included and unfloored:
// the slips' step alone lets the carcass's energy fall by less than its force's work near the peak. Where no slips give
// the force (wound past the peak) the slips' step stands and the patch slides.
TyreForce TransientStep::take_spring_step(const ContactSlips& start, const TyreForce& start_force,
                                          TyreForce relaxed_force, TyreSlopes& slopes) {
    const CarcassStiffness c = carcass_stiffness(t_, at_);
    const TyreForce target{.longitudinal_n = start_force.longitudinal_n + c.longitudinal_n_per_m *
                                                                              contact_.relaxation.longitudinal_m *
                                                                              (contact_.kappa - start.kappa),
                           .lateral_n = start_force.lateral_n + c.lateral_n_per_m * contact_.relaxation.lateral_m *
                                                                    (contact_.tan_alpha - start.tan_alpha)};
    const std::optional<ContactSlips> found = slips_for_force(formula_, slips(), relaxed_force, target, slopes);
    if (!found || (found->kappa == contact_.kappa && found->tan_alpha == contact_.tan_alpha)) {
        return relaxed_force;
    }

    move_to({.kappa = std::clamp(found->kappa, t_.kpumin, t_.kpumax), .tan_alpha = found->tan_alpha});
    return force_here(&slopes);
}

// MF's low-speed damping: the force's slips are the contact point's plus k / K times the slip velocity, K the slip or
// cornering stiffness on this road: a damper k V_s in parallel with the spring at small slips, saturating with the
// formula. It only ever takes energy: on the falling branch a larger slip gives less force and the offset would push
// the patch the way it slides, so there it adds nothing. One force or the other whole: a mix of the two would pass the
// friction ellipse.
TyreForce TransientStep::damped(const TyreForce& carcass, double share) {
    const CarcassDamping damping = carcass_damping(t_, at_, relaxation_scale_);
    const double k_x = slip_stiffness(t_, at_);
    const double k_y = cornering_stiffness(t_, at_.load_n, at_.friction, at_.speed_m_s) * at_.cornering_stiffness_scale;
    const ContactSlips offset{
        .kappa =
            contact_.kappa + (k_x > 0 ? share * damping.longitudinal_n_s_per_m / k_x : 0) * wheel_.longitudinal_m_s,
        .tan_alpha = contact_.tan_alpha + (k_y > 0 ? share * damping.lateral_n_s_per_m / k_y : 0) * wheel_.lateral_m_s};
    const TyreForce force = force_at(formula_, offset);
    const double damper_power_w = (force.longitudinal_n - carcass.longitudinal_n) * wheel_.longitudinal_m_s +
                                  (force.lateral_n - carcass.lateral_n) * wheel_.lateral_m_s;
    return damper_power_w > 0 ? force : carcass;
}

TransientForce TransientStep::run() {
    // the lengths the last sub-step left; at the first, those at the contact slips as they stand
    if (!(contact_.relaxation.longitudinal_m > 0 && contact_.relaxation.lateral_m > 0)) {
        TyreSlopes slopes;
        force_here(&slopes);
        contact_.relaxation = transient_relaxation_lengths(t_, at_, slopes);
    }

    TyreForce start_force = hold_carried_force();
    Sliding slides = sliding();
    if (turns_against(slides)) {
        start_force = stick();
        slides = {.kappa = false, .tan_alpha = false};
    }

    const ContactSlips start = slips();
    relax_slips(slides);
    TyreSlopes slopes;
    TyreForce carcass = force_here(&slopes);
    if (!slides.kappa && !slides.tan_alpha) {
        carcass = take_spring_step(start, start_force, carcass, slopes);
    }

    take_slopes(slopes);
    contact_.carried = carcass;
    const double share = low_speed_damping_share(t_, wheel_.rolling_m_s);
    return {.force = share > 0 ? damped(carcass, share) : carcass, .carcass = carcass};
}

}  // namespace

TyreForce hold_carried_force(const TyreCoefficients& t, const TyreConditions& at, TransientSlips& contact,
                             const WheelSlipVelocities& wheel, double h, double relaxation_scale) {
    return TransientStep(t, at, contact, wheel, h, relaxation_scale).hold_carried_force();
}

TransientForce transient_tyre(const TyreCoefficients& t, TransientSlips& contact, const WheelSlipVelocities& wheel,
                              double h, const TyreConditions& at, double relaxation_scale) {
    if (!(at.load_n > 0)) {
        contact = {};
        return {};
    }

    return TransientStep(t, at, contact, wheel, h, relaxation_scale).run();
}

}  // namespace vehicle_dynamics
