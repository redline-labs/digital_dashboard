// The supply of the valves: the fail-safe relay, the rail behind it and the ASIC's test supply.
//
//   battery --[relay contact]--+-- rail --+-- coil -- its low-side driver (twelve of them)
//           --[test_ohms]------+          +-- bleed_ohms (the ADC's divider, the drivers' diagnostic currents)
//
// The contact follows the relay's coil after a delay. Closed it ties the rail to the battery, its own resistance
// neglected. Open, the rail is an RC node that the test supply charges and that the bleed and every conducting coil
// discharge; the currents are milliamps then, so a coil counts as its resistance.
//
// The ADC channel that reads the rail (the ASIC's register 0x050) is a node of its own beside it, fitted to a unit:
//   - it converts every conversion period; a read returns the last conversion;
//   - its level is in counts above a floor of 3. The test supply drives it toward a level that a conducting coil
//     divides; when that goes off, the drive decays first and the node follows it, so the fall starts slowly;
//   - the closed contact ties it to the battery.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "common/common.h"

namespace sim::mk60e5 {

enum class RelayFault : uint8_t { None = 0, StuckOpen = 1, StuckClosed = 2 };

inline constexpr double kNominalBatteryVolts = 13.5;

// Chosen: 11 mA through the test resistor do not move a valve. Nothing shows the capacitance or the bleed.
inline constexpr double kRailFarads = 2.2e-6;
inline constexpr double kTestSupplyOhms = 1200;
inline constexpr double kRailBleedOhms = 4700;
inline constexpr double kRailLowVolts = 7.0;  // below it the drivers' outputs read as not supplied

// Measured (November 2026), as are the ADC's: the rail reads full scale in the 1 ms sample after the request, and
// leaves it 0.2 ms after the release.
inline constexpr double kRelayPickUpSeconds = 0.0005;
inline constexpr double kRelayDropOutSeconds = 0.0002;

inline constexpr double kRailAdcConversionSeconds = 115.5e-6;          // from power-on
inline constexpr double kRailAdcConfiguredConversionSeconds = 125e-6;  // after 0x00F was written to register 0x100
inline constexpr double kRailAdcFloorCounts = 3;                       // with everything off it reads 2 to 4
inline constexpr double kRailAdcTestCountsPerVolt = 96.7;              // the test supply's level, per battery volt
inline constexpr double kRailAdcClosedCountsPerVolt = 100;             // the closed relay's
inline constexpr double kRailAdcTauTestSeconds = 0.50e-3;              // the rise with the test supply
inline constexpr double kRailAdcTauBleedSeconds = 0.54e-3;             // the fall without it
inline constexpr double kRailAdcTestOnLagSeconds = 45e-6;  // from the register write until the test supply acts
inline constexpr double kRailAdcTestOffLagSeconds = 110e-6;
inline constexpr double kRailAdcTestFallSeconds = 100e-6;  // the time constant of its drive once it is off

class ValveSupply {
   public:
    double battery_volts = kNominalBatteryVolts;
    double adc_conversion_seconds = kRailAdcConversionSeconds;
    RelayFault fault = RelayFault::None;

    double rail_volts() const {
        return state_.rail_volts;
    }
    bool low() const {
        return state_.rail_volts < kRailLowVolts;
    }
    bool coil_energised() const {
        return state_.coil_energised;
    }
    bool closed() const {
        return fault == RelayFault::StuckClosed || (fault == RelayFault::None && state_.contact_closed);
    }

    // The relay coil's drive from `t` on, in ticks of a clock of `hz`.
    void drive(bool energise, uint64_t t, uint64_t hz);
    // When the contact will follow, kNever if it does already.
    uint64_t contact_moves_at() const {
        return state_.contact_moves_at;
    }
    // Moves it if that time has come.
    void settle_contact(uint64_t t);

    // `dt` seconds of constant drive, `load` the conductance of the conducting coils (siemens). Returns the mean rail
    // voltage, which the coils see.
    double advance(double dt, bool test_supply_on, double load);
    // The ADC's node over the same piece, from tick `from` to `to`, with the conversions up to `to` and with it.
    void advance_adc(uint64_t from, uint64_t to, uint64_t hz, bool test_supply_on, double load);
    // The last conversion.
    uint16_t adc() const {
        return state_.adc_converted;
    }
    void start_conversions(uint64_t now) {
        state_.adc_next_conversion = now;
    }

    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);

   private:
    void relax_adc(double dt, double load);

    // (A snapshot takes the bytes: no padding.)
    struct State {
        double rail_volts = 0;
        uint64_t contact_moves_at = kNever;
        double adc_node = 0;                     // counts above the floor
        double adc_source = 0;                   // what the test supply drives the node toward, likewise
        uint64_t adc_test_switches_at = kNever;  // when adc_test_on follows adc_test_commanded
        uint64_t adc_next_conversion = 0;
        uint16_t adc_converted = 0;
        bool coil_energised = false;
        bool contact_closed = false;
        bool adc_test_on = false;
        bool adc_test_commanded = false;
        std::array<uint8_t, 2> unused = {};
    };
    State state_;
};

}  // namespace sim::mk60e5
