#include "mk60e5/board/valve_supply.h"

#include <algorithm>
#include <cmath>

#include "common/snapshot_io.h"

namespace sim::mk60e5 {

using common::get_value;
using common::put_value;

namespace {

constexpr long kAdcFullScale = 0x3FF;
// Rates closer than this, relative to one of them, count as equal.
constexpr double kEqualRates = 1e-9;

uint64_t rounded_ticks(double seconds, uint64_t hz) {
    return uint64_t(std::llround(seconds * double(hz)));
}

}  // namespace

void ValveSupply::drive(bool energise, uint64_t t, uint64_t hz) {
    if (energise == state_.coil_energised) {
        return;
    }

    state_.coil_energised = energise;
    const double delay = energise ? kRelayPickUpSeconds : kRelayDropOutSeconds;
    state_.contact_moves_at = energise == state_.contact_closed ? kNever : t + uint64_t(delay * double(hz));
}

void ValveSupply::settle_contact(uint64_t t) {
    if (state_.contact_moves_at <= t) {
        state_.contact_closed = state_.coil_energised;
        state_.contact_moves_at = kNever;
    }
}

double ValveSupply::advance(double dt, bool test_supply_on, double load) {
    if (dt <= 0) {
        return state_.rail_volts;
    }
    if (closed()) {
        state_.rail_volts = battery_volts;
        return battery_volts;
    }

    // C dv/dt = (battery - v) / test_ohms, with the test supply on, - v / bleed_ohms - v load
    const double conductance = 1.0 / kRailBleedOhms + (test_supply_on ? 1.0 / kTestSupplyOhms : 0.0) + load;
    const double asymptote = (test_supply_on ? battery_volts / kTestSupplyOhms : 0.0) / conductance;
    const double tau = kRailFarads / conductance;
    const double decay = std::exp(-dt / tau);
    const double mean = asymptote + (state_.rail_volts - asymptote) * tau / dt * (1 - decay);
    state_.rail_volts = asymptote + (state_.rail_volts - asymptote) * decay;
    return mean;
}

// The node over `dt` seconds in which nothing switches.
void ValveSupply::relax_adc(double dt, double load) {
    // A coil divides the test supply's level against its resistor.
    const double level = std::max(0.0, battery_volts * kRailAdcTestCountsPerVolt - kRailAdcFloorCounts);
    const double loaded_level = level / (1 + load * kTestSupplyOhms);
    if (closed()) {
        state_.adc_node = battery_volts * kRailAdcClosedCountsPerVolt - kRailAdcFloorCounts;
        state_.adc_source = state_.adc_test_on ? loaded_level : 0;
        return;
    }
    if (dt <= 0) {
        return;
    }
    if (state_.adc_test_on) {
        state_.adc_source = loaded_level;
        state_.adc_node = loaded_level + (state_.adc_node - loaded_level) * std::exp(-dt / kRailAdcTauTestSeconds);
        return;
    }

    // Off: dn/dt = (s - n - n bleed_ohms load) / tau_bleed, and s falls with its own time constant. How a coil loads
    // the node then is not measured: taken against the bleed.
    const double rate = (1 + load * kRailBleedOhms) / kRailAdcTauBleedSeconds;
    const double source_rate = 1 / kRailAdcTestFallSeconds;
    const double decay = std::exp(-dt * rate);
    const double source_decay = std::exp(-dt * source_rate);
    const bool equal = std::abs(rate - source_rate) <= kEqualRates * rate;
    const double forced =
        equal ? state_.adc_source / kRailAdcTauBleedSeconds * dt * decay
              : state_.adc_source / kRailAdcTauBleedSeconds / (rate - source_rate) * (source_decay - decay);
    state_.adc_node = state_.adc_node * decay + forced;
    state_.adc_source *= source_decay;
}

void ValveSupply::advance_adc(uint64_t from, uint64_t to, uint64_t hz, bool test_supply_on, double load) {
    if (hz == 0 || to < from) {
        return;
    }

    if (test_supply_on != state_.adc_test_commanded) {
        state_.adc_test_commanded = test_supply_on;
        const double lag = test_supply_on ? kRailAdcTestOnLagSeconds : kRailAdcTestOffLagSeconds;
        state_.adc_test_switches_at = state_.adc_test_on == test_supply_on ? kNever : from + rounded_ticks(lag, hz);
    }

    const uint64_t period = std::max<uint64_t>(1, rounded_ticks(adc_conversion_seconds, hz));
    uint64_t& next_conversion = state_.adc_next_conversion;
    if (next_conversion < from) {  // the clock jumped
        next_conversion += (from - next_conversion + period - 1) / period * period;
    }

    for (uint64_t t = from;;) {
        const uint64_t event = std::min(next_conversion, state_.adc_test_switches_at);
        relax_adc(double(std::min(event, to) - t) / double(hz), load);
        if (event > to) {
            return;
        }

        t = event;
        if (t == state_.adc_test_switches_at) {
            state_.adc_test_on = state_.adc_test_commanded;
            state_.adc_test_switches_at = kNever;
        }
        if (t == next_conversion) {
            const long counts = std::lround(kRailAdcFloorCounts + state_.adc_node);
            state_.adc_converted = uint16_t(std::clamp(counts, 0L, kAdcFullScale));
            next_conversion += period;
        }
    }
}

void ValveSupply::save(std::vector<uint8_t>& out) const {
    put_value(out, battery_volts);
    put_value(out, adc_conversion_seconds);
    put_value(out, fault);
    put_value(out, state_);
}

void ValveSupply::load(const uint8_t*& in) {
    get_value(in, battery_volts);
    get_value(in, adc_conversion_seconds);
    get_value(in, fault);
    get_value(in, state_);
}

}  // namespace sim::mk60e5
