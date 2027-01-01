// One sub-step of a driven axle: two wheels, an open differential with a speed-sensing lock, and a friction brake on
// each wheel, all taken at the sub-step's end.
//
// The speeds at the end are w' = w_free + h A (x + l (-1, 1)), with w_free the speeds from the drive and road torques
// alone, A the open differential's mobility (own on the diagonal, cross off it), x the brakes' torques and l the lock's
// from the left wheel to the right, l = clamp(k (w'_L - w'_R), +-lock_max). Each brake is friction: x_i = -K_i
// sign(w'_i) while its wheel turns, and anywhere within +-K_i while it holds the wheel at rest. So a brake that holds
// its wheel gives only the torque that holds it, and only that reaches the other wheel through the carrier. Taken
// implicitly, the step is the minimum of a strictly convex function (Moreau's time-stepping of a sweeping process;
// Acary and Brogliato, Numerical Methods for Nonsmooth Dynamical Systems, 2008): it has exactly one solution.
#pragma once

namespace vehicle_dynamics {

struct RearAxleProblem {
    double free_left = 0;  // rad/s at the sub-step's end without the brakes and the lock
    double free_right = 0;
    double own = 0;  // 1/(kg m^2): a torque's effect on its own wheel's speed, and on the other's
    double cross = 0;
    double wheel_inertia = 0;  // kg m^2: the speeds' difference sees the wheels' own inertia only
    double h = 0;
    double lock_nm_per_rad_s = 0;  // k
    double lock_max_nm = 0;
    double brake_left_nm = 0;  // K, at least 0
    double brake_right_nm = 0;
};

struct RearAxleSolution {
    double left = 0;  // rad/s at the sub-step's end
    double right = 0;
    double brake_left_nm = 0;  // the brakes' torques on the wheels, the lock's from the left wheel to the right
    double brake_right_nm = 0;
    double lock_nm = 0;
    bool solved = false;  // false: rounding at a mode's boundary left none consistent
};

RearAxleSolution solve_rear_axle(const RearAxleProblem& problem);

}  // namespace vehicle_dynamics
