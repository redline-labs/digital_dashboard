#include "vehicle_dynamics/rear_axle.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace vehicle_dynamics {

namespace {

// (a bound is met within the rounding of the torques it compares)
constexpr double kRelative = 1e-12;

// A brake's wheel turns forwards (x = -K, w' > 0), backwards (x = +K, w' < 0) or is held (w' = 0, |x| <= K); a brake
// without torque gives nothing either way.
enum class Mode { kForward, kBackward, kHeld, kFree };

// Likeliest first: turning the way the wheel would turn without the brake.
std::array<Mode, 3> modes_of(double free_speed, double brake_nm) {
    if (!(brake_nm > 0)) {
        return {Mode::kFree, Mode::kFree, Mode::kFree};
    }

    return free_speed < 0 ? std::array{Mode::kBackward, Mode::kHeld, Mode::kForward}
                          : std::array{Mode::kForward, Mode::kHeld, Mode::kBackward};
}

double turning_torque(Mode mode, double brake_nm) {
    switch (mode) {
        case Mode::kForward: return -brake_nm;
        case Mode::kBackward: return brake_nm;
        case Mode::kHeld:
        case Mode::kFree: return 0;
    }

    return 0;
}

// Whether a wheel's end speed and brake torque are what the mode says. A held wheel's speed is 0, not its rounding.
bool consistent(Mode mode, double& speed, double torque, double brake_nm) {
    switch (mode) {
        case Mode::kForward: return speed > 0;
        case Mode::kBackward: return speed < 0;
        case Mode::kHeld: speed = 0; return std::abs(torque) <= brake_nm * (1 + kRelative);
        case Mode::kFree: return true;
    }

    return false;
}

// The lock is linear in the brakes' torques within its limit and constant at either limit.
enum class LockPiece { kWithin, kUpper, kLower };

class Axle {
   public:
    explicit Axle(const RearAxleProblem& problem) : p_(problem) {
    }

    // Each combination of the brakes' modes and the lock's piece leaves the end speeds affine in the unknown torques of
    // the held wheels; the first whose solution satisfies its own conditions is the step's.
    RearAxleSolution solve() const {
        for (LockPiece piece : pieces()) {
            if (piece != LockPiece::kWithin && !(lock_rate_ > 0)) {
                continue;  // no lock: nothing to saturate
            }

            const Affine ends = ends_on(piece);
            for (Mode left : modes_of(p_.free_left, p_.brake_left_nm)) {
                for (Mode right : modes_of(p_.free_right, p_.brake_right_nm)) {
                    if (const auto solution = try_modes(piece, ends, left, right)) {
                        return *solution;
                    }
                }
            }
        }

        return {};
    }

   private:
    struct Torques {
        double left;
        double right;
    };

    // w' = b + M x on a piece of the lock.
    struct Affine {
        double b_left;
        double b_right;
        double m_own;
        double m_cross;
    };

    // Backward Euler on the speeds' difference: T = k dw', dw' = dw_free + h (x_L - x_R) / J - 2 h T / J.
    double unclamped_lock(const Torques& x) const {
        return lock_rate_ * (free_difference_ + p_.h * inv_j_ * (x.left - x.right));
    }

    // The piece the free speeds put the lock on first.
    std::array<LockPiece, 3> pieces() const {
        const double lock = unclamped_lock({0, 0});
        if (lock > p_.lock_max_nm) {
            return {LockPiece::kUpper, LockPiece::kWithin, LockPiece::kLower};
        }
        if (lock < -p_.lock_max_nm) {
            return {LockPiece::kLower, LockPiece::kWithin, LockPiece::kUpper};
        }

        return {LockPiece::kWithin, LockPiece::kUpper, LockPiece::kLower};
    }

    Affine ends_on(LockPiece piece) const {
        const bool within = piece == LockPiece::kWithin;
        const double limit_nm = piece == LockPiece::kUpper ? p_.lock_max_nm : -p_.lock_max_nm;
        const double lock0 = within ? lock_rate_ * free_difference_ : limit_nm;
        const double q = within ? lock_rate_ * p_.h * inv_j_ * inv_j_ : 0;
        return {.b_left = p_.free_left - p_.h * lock0 * inv_j_,
                .b_right = p_.free_right + p_.h * lock0 * inv_j_,
                .m_own = p_.h * (p_.own - q),
                .m_cross = p_.h * (p_.cross + q)};
    }

    bool on_piece(LockPiece piece, double lock_nm) const {
        const double slack = kRelative * (std::abs(lock_nm) + p_.lock_max_nm);
        switch (piece) {
            case LockPiece::kWithin: return std::abs(lock_nm) <= p_.lock_max_nm + slack;
            case LockPiece::kUpper: return lock_nm >= p_.lock_max_nm - slack;
            case LockPiece::kLower: return lock_nm <= -p_.lock_max_nm + slack;
        }

        return false;
    }

    // The brakes' torques in their modes: a held wheel's is the one that leaves it at rest.
    Torques torques_of(const Affine& ends, Mode left, Mode right) const {
        const auto& [b_left, b_right, m_own, m_cross] = ends;
        Torques x{turning_torque(left, p_.brake_left_nm), turning_torque(right, p_.brake_right_nm)};
        if (left == Mode::kHeld && right == Mode::kHeld) {
            const double det = m_own * m_own - m_cross * m_cross;
            return {(-b_left * m_own + b_right * m_cross) / det, (-b_right * m_own + b_left * m_cross) / det};
        }
        if (left == Mode::kHeld) {
            x.left = -(b_left + m_cross * x.right) / m_own;
        } else if (right == Mode::kHeld) {
            x.right = -(b_right + m_cross * x.left) / m_own;
        }

        return x;
    }

    std::optional<RearAxleSolution> try_modes(LockPiece piece, const Affine& ends, Mode left, Mode right) const {
        const Torques x = torques_of(ends, left, right);
        const double unclamped = unclamped_lock(x);
        if (!on_piece(piece, unclamped)) {
            return std::nullopt;
        }

        const double lock = std::clamp(unclamped, -p_.lock_max_nm, p_.lock_max_nm);
        double left_end = p_.free_left + p_.h * (p_.own * x.left + p_.cross * x.right) - p_.h * lock * inv_j_;
        double right_end = p_.free_right + p_.h * (p_.cross * x.left + p_.own * x.right) + p_.h * lock * inv_j_;
        if (!consistent(left, left_end, x.left, p_.brake_left_nm) ||
            !consistent(right, right_end, x.right, p_.brake_right_nm)) {
            return std::nullopt;
        }

        return RearAxleSolution{.left = left_end,
                                .right = right_end,
                                .brake_left_nm = std::clamp(x.left, -p_.brake_left_nm, p_.brake_left_nm),
                                .brake_right_nm = std::clamp(x.right, -p_.brake_right_nm, p_.brake_right_nm),
                                .lock_nm = lock,
                                .solved = true};
    }

    const RearAxleProblem& p_;
    double inv_j_ = 1 / p_.wheel_inertia;
    double free_difference_ = p_.free_left - p_.free_right;
    double lock_rate_ = p_.lock_nm_per_rad_s / (1 + 2 * p_.lock_nm_per_rad_s * p_.h * inv_j_);
};

}  // namespace

RearAxleSolution solve_rear_axle(const RearAxleProblem& problem) {
    return Axle(problem).solve();
}

}  // namespace vehicle_dynamics
