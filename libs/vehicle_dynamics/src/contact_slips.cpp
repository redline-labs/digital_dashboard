#include "contact_slips.h"

#include <cmath>
#include <numbers>

namespace vehicle_dynamics::internal {

TyreForce force_at(Formula& formula, const ContactSlips& slips, TyreSlopes* slopes) {
    return formula(slips.kappa, -std::atan(slips.tan_alpha), slopes);
}

namespace {

constexpr int kMaxIterations = 30;

// How far the force is from the target.
struct ForceError {
    double longitudinal;
    double lateral;
    double size;
};

// The slips so far and the error there.
struct Iterate {
    ContactSlips slips;
    ForceError error;
};

// The force's derivatives: [longitudinal, lateral] by [kappa, tan_alpha].
struct Jacobian {
    double x_kappa = 0;
    double x_tan_alpha = 0;
    double y_kappa = 0;
    double y_tan_alpha = 0;
};

ForceError error_of(const TyreForce& force, const TyreForce& target) {
    const double longitudinal = force.longitudinal_n - target.longitudinal_n;
    const double lateral = force.lateral_n - target.lateral_n;
    return {.longitudinal = longitudinal, .lateral = lateral, .size = std::hypot(longitudinal, lateral)};
}

ForceError error_at(Formula& formula, const ContactSlips& slips, const TyreForce& target) {
    return error_of(force_at(formula, slips), target);
}

// By central differences, so that the left and right tyres, their slips and forces negated, stay mirror images to the
// bit.
Jacobian jacobian_at(Formula& formula, const ContactSlips& x, const TyreForce& target) {
    constexpr double kDifference = 1e-7;
    const ForceError kp = error_at(formula, {.kappa = x.kappa + kDifference, .tan_alpha = x.tan_alpha}, target);
    const ForceError km = error_at(formula, {.kappa = x.kappa - kDifference, .tan_alpha = x.tan_alpha}, target);
    const ForceError tp = error_at(formula, {.kappa = x.kappa, .tan_alpha = x.tan_alpha + kDifference}, target);
    const ForceError tm = error_at(formula, {.kappa = x.kappa, .tan_alpha = x.tan_alpha - kDifference}, target);
    return {.x_kappa = (kp.longitudinal - km.longitudinal) / (2 * kDifference),
            .x_tan_alpha = (tp.longitudinal - tm.longitudinal) / (2 * kDifference),
            .y_kappa = (kp.lateral - km.lateral) / (2 * kDifference),
            .y_tan_alpha = (tp.lateral - tm.lateral) / (2 * kDifference)};
}

// The step that makes the error 0 in the linear model; empty where the Jacobian is singular.
std::optional<ContactSlips> newton_step(const Jacobian& j, const ForceError& error) {
    const double det = j.x_kappa * j.y_tan_alpha - j.x_tan_alpha * j.y_kappa;
    if (!(std::abs(det) > 0)) {
        return std::nullopt;
    }

    return ContactSlips{.kappa = -(j.y_tan_alpha * error.longitudinal - j.x_tan_alpha * error.lateral) / det,
                        .tan_alpha = -(-j.y_kappa * error.longitudinal + j.x_kappa * error.lateral) / det};
}

// The step, halved until the error falls; empty when it does not.
std::optional<Iterate> damped_step(Formula& formula, const Iterate& x, const ContactSlips& step,
                                   const TyreForce& target) {
    constexpr double kLeastShare = 1e-3;
    for (double share = 1; share > kLeastShare; share /= 2) {
        const ContactSlips next{.kappa = x.slips.kappa + share * step.kappa,
                                .tan_alpha = x.slips.tan_alpha + share * step.tan_alpha};
        const ForceError error = error_at(formula, next, target);
        if (error.size < x.error.size) {
            return Iterate{.slips = next, .error = error};
        }
    }

    return std::nullopt;
}

// `sliding` scaled down along its own direction until the force has the target's magnitude: the factor stepped up from
// 2^-24 by sqrt(2), then bisected between the last two steps.
ContactSlips scaled_to_magnitude(Formula& formula, const ContactSlips& sliding, double target_n) {
    constexpr int kFirstExponent = -24;
    constexpr int kBisections = 24;
    auto magnitude = [&](double scale) {
        const TyreForce force =
            force_at(formula, {.kappa = scale * sliding.kappa, .tan_alpha = scale * sliding.tan_alpha});
        return std::hypot(force.longitudinal_n, force.lateral_n);
    };

    double below = 0;
    double above = 1;
    for (double scale = std::ldexp(1.0, kFirstExponent); scale < 1; scale *= std::numbers::sqrt2) {
        if (magnitude(scale) >= target_n) {
            above = scale;
            break;
        }

        below = scale;
    }

    for (int i = 0; i < kBisections; i++) {
        const double mid = (below + above) / 2;
        (magnitude(mid) < target_n ? below : above) = mid;
    }

    return {.kappa = above * sliding.kappa, .tan_alpha = above * sliding.tan_alpha};
}

}  // namespace

std::optional<ContactSlips> slips_for_force(Formula& formula, const ContactSlips& x, const TyreForce& at_x,
                                            const TyreForce& target, const TyreSlopes& seed) {
    const double tolerance_n = 1e-10 * std::hypot(target.longitudinal_n, target.lateral_n) + 1e-7;
    Iterate now{.slips = x, .error = error_of(at_x, target)};

    // A sub-step moves the slips little, so one Jacobian serves, and the last sub-step's local slopes (the diagonal)
    // cost no evaluation. A step that cuts the error by less than 4 takes the Jacobian afresh.
    bool fresh = !rising(seed);
    Jacobian jacobian =
        fresh ? jacobian_at(formula, x, target) : Jacobian{.x_kappa = seed.longitudinal, .y_tan_alpha = seed.lateral};

    for (int iteration = 0; iteration < kMaxIterations && now.error.size > tolerance_n; iteration++) {
        const std::optional<ContactSlips> step = newton_step(jacobian, now.error);
        if (!step) {
            return std::nullopt;
        }

        const std::optional<Iterate> next = damped_step(formula, now, *step, target);
        if (!next && fresh) {
            return std::nullopt;
        }

        fresh = !next || next->error.size / now.error.size > 0.25;
        if (next) {
            now = *next;
        }
        if (fresh) {
            jacobian = jacobian_at(formula, now.slips, target);
        }
    }

    return now.error.size <= tolerance_n ? std::optional(now.slips) : std::nullopt;
}

// The force at small slips does not lie along the slips (the slip and cornering stiffnesses differ, and the zero-slip
// forces shift it), so the scaled slips alone would turn the force as the patch sticks.
ContactSlips sticking_slips(Formula& formula, const ContactSlips& sliding, const TyreForce& target) {
    const double target_n = std::hypot(target.longitudinal_n, target.lateral_n);
    const double tolerance_n = 1e-6 * target_n + 1e-3;
    const ContactSlips scaled = scaled_to_magnitude(formula, sliding, target_n);
    Iterate now{.slips = scaled, .error = error_at(formula, scaled, target)};

    for (int iteration = 0; iteration < kMaxIterations && now.error.size > tolerance_n; iteration++) {
        const std::optional<ContactSlips> step = newton_step(jacobian_at(formula, now.slips, target), now.error);
        const std::optional<Iterate> next = step ? damped_step(formula, now, *step, target) : std::nullopt;
        if (!next) {
            break;
        }

        now = *next;
    }

    TyreSlopes slopes;
    force_at(formula, now.slips, &slopes);
    return now.error.size <= tolerance_n && rising(slopes) ? now.slips : scaled;
}

}  // namespace vehicle_dynamics::internal
