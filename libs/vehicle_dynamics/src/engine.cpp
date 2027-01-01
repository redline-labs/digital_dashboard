#include "vehicle_dynamics/engine.h"

#include <algorithm>

#include "curve.h"

namespace vehicle_dynamics {

double EngineParams::full_load_nm(double rpm) const {
    const std::span<const TorquePoint> curve(full_load.data(), static_cast<std::size_t>(full_load_points));
    return internal::interpolate(curve, &TorquePoint::rpm, &TorquePoint::nm, rpm);
}

double EngineParams::overrun_nm(double rpm) const {
    const double range = std::max(1.0, rev_limit_rpm - overrun_min_rpm);
    const double share = std::clamp((rpm - overrun_min_rpm) / range, 0.0, 1.0);
    return overrun_torque_nm + (overrun_redline_torque_nm - overrun_torque_nm) * share;
}

double EngineParams::driver_wish_nm(double pedal, double rpm) const {
    const double rev_limiter =
        rpm < rev_limit_rpm ? 1.0 : std::max(0.0, 1 - (rpm - rev_limit_rpm) / rev_limit_range_rpm);
    const double throttle = pedal * full_load_nm(rpm) * rev_limiter;
    if (pedal >= kOverrunPedal || rpm <= overrun_min_rpm) {
        return throttle;
    }

    const double closed = 1 - pedal / kOverrunPedal;
    return overrun_nm(rpm) * closed + throttle;
}

}  // namespace vehicle_dynamics
