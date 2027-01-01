// An engine and its gearbox as numbers, for a driving model that works out the drive torque. Of these Vehicle itself
// uses only the inertia and the idle speed (the engine turns with the rear axle while the clutch is in).
#pragma once

#include <array>
#include <cstddef>

namespace vehicle_dynamics {

struct TorquePoint {
    double rpm;
    double nm;
};

struct EngineParams {
    static constexpr int kMaxCurvePoints = 12;
    static constexpr int kGearCount = 6;

    std::array<TorquePoint, kMaxCurvePoints> full_load{};
    int full_load_points = 0;
    std::array<double, kGearCount> gear_ratios{};
    double final_drive_ratio = 0;
    double idle_rpm = 0;
    double rev_limit_rpm = 0;        // the torque falls from full here ...
    double rev_limit_range_rpm = 0;  // ... to zero this much higher
    // for a gearbox that follows the vehicle speed
    double upshift_rpm = 0;
    double downshift_rpm = 0;
    // the closed throttle drags above the overrun speed, more the faster the engine turns; the clutch opens below
    double overrun_torque_nm = 0;  // not above 0
    double overrun_min_rpm = 0;
    double overrun_redline_torque_nm = 0;  // the drag at the rev limit
    // A torque request takes effect after a dead time; the air path (throttle, intake) follows its target with a
    // first-order lag; the ignition cuts below what the air path gives at once.
    double torque_delay_s = 0;
    double air_path_lag_s = 0;
    // crank, flywheel and clutch: with the clutch in it slows the driven wheels' spin-up by the ratio squared
    double inertia_kgm2 = 0;

    // Piecewise linear, held beyond the first and last points; 0 without a curve.
    double full_load_nm(double rpm) const;
    // the drag on the overrun at an engine speed (overrun_min_rpm and up)
    double overrun_nm(double rpm) const;
    // The torque the driver asks for at the crank: pedal x full load x rev limiter. Above overrun_min_rpm a pedal under
    // kOverrunPedal blends linearly into the overrun's drag at 0, so that the torque has no step on the pedal's travel.
    static constexpr double kOverrunPedal = 0.05;
    double driver_wish_nm(double pedal, double rpm) const;
    // gearbox x final drive of gear index `gear` (0 = first)
    double overall_ratio(int gear) const {
        return gear_ratios[static_cast<std::size_t>(gear)] * final_drive_ratio;
    }
};

}  // namespace vehicle_dynamics
