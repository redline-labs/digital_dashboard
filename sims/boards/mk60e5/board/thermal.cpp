#include "mk60e5/board/thermal.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>

#include <spdlog/spdlog.h>

namespace sim::mk60e5 {

namespace {

// The node's temperature after `dt` seconds of `watts`.
double heated(const ThermalNode& node, double temp_c, double watts, double ambient_c, double dt) {
    const double final_c = ambient_c + watts * node.kelvin_per_watt;
    return final_c + (temp_c - final_c) * std::exp(-dt / (node.kelvin_per_watt * node.joules_per_kelvin));
}

void update_shutdown(const ShutdownLimits& limits, double temp_c, bool& shut_down, uint32_t& trips) {
    if (!shut_down && temp_c > limits.trip_c) {
        shut_down = true;
        trips++;
    } else if (shut_down && temp_c < limits.reset_c) {
        shut_down = false;
    }
}

// A current that is not a number makes every temperature one, and then no shutdown comes: said once per process.
std::atomic<bool> g_lost_logged{false};

void check_finite(double temp_c, const std::string& node) {
    if (std::isfinite(temp_c) || g_lost_logged.exchange(true, std::memory_order_relaxed)) {
        return;
    }

    SPDLOG_ERROR("thermal: the temperature of {} is {}: the model's state is lost from here on", node, temp_c);
}

}  // namespace

void Thermal::start(double ambient) {
    active = true;
    ambient_c = ambient;
    coil_temp_c.fill(ambient);
    die_temp_c = ambient;
    stage_temp_c = ambient;
}

void Thermal::step(double dt, const std::array<double, SolenoidBank::kCount>& coil_amps, double pump_amps,
                   SolenoidBank& bank) {
    if (!active || dt <= 0) {
        return;
    }

    double die_watts = kDieQuiescentWatts;
    for (int valve = 0; valve < SolenoidBank::kCount; valve++) {
        const double amps = coil_amps[size_t(valve)];
        const double ohms = bank.params(valve).ohms * bank.resistance_scale(valve);
        double& temp_c = coil_temp_c[size_t(valve)];
        temp_c = heated(kCoilNode, temp_c, amps * amps * ohms, ambient_c, dt);
        bank.set_resistance_scale(valve, 1 + kCopperPerKelvin * (temp_c - kCopperReferenceC));
        check_finite(temp_c, "coil " + std::to_string(valve));
        coil_peak_c = std::max(coil_peak_c, temp_c);
        die_watts += amps * amps * kDriverOnOhms;
    }

    die_temp_c = heated(kDieNode, die_temp_c, die_watts, ambient_c, dt);
    stage_temp_c = heated(kPumpStageNode, stage_temp_c, pump_amps * pump_amps * kPumpStageOnOhms, ambient_c, dt);
    check_finite(die_temp_c, "the driver die");
    check_finite(stage_temp_c, "the pump stage");
    die_peak_c = std::max(die_peak_c, die_temp_c);
    stage_peak_c = std::max(stage_peak_c, stage_temp_c);
    update_shutdown(kDieShutdown, die_temp_c, die_shutdown, die_trips);
    update_shutdown(kPumpStageShutdown, stage_temp_c, stage_shutdown, stage_trips);
}

}  // namespace sim::mk60e5
