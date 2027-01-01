// The contact slips at which the formula gives a force: the inverse of the Magic Formula near a pair of slips. Internal
// to the library.
#pragma once

#include <optional>

#include "formula.h"

namespace vehicle_dynamics::internal {

struct ContactSlips {
    double kappa;
    double tan_alpha;  // against the ISO slip angle's sign
};

TyreForce force_at(Formula& formula, const ContactSlips& slips, TyreSlopes* slopes = nullptr);

inline bool rising(const TyreSlopes& slopes) {
    return slopes.longitudinal > 0 && slopes.lateral > 0;
}

// The slips near `x`, where the force is `at_x`, at which it is `target`: by the chord method from the local slopes
// `seed`, to 1e-10 of the force (and 0.1 uN). Empty when it does not converge.
std::optional<ContactSlips> slips_for_force(Formula& formula, const ContactSlips& x, const TyreForce& at_x,
                                            const TyreForce& target, const TyreSlopes& seed);

// The slips at which a patch sliding at `sliding` sticks again with the force `target`: on the rising part of the
// curve, both components of the force, by Newton's method from `sliding` scaled down to the force's magnitude. Where
// that does not converge onto the rising part, the scaled slips.
ContactSlips sticking_slips(Formula& formula, const ContactSlips& sliding, const TyreForce& target);

}  // namespace vehicle_dynamics::internal
