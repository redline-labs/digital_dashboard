// The twelve valve solenoids of the hydraulic unit, as RL loads behind the ASIC's drivers.
//
// Valves 0 to 3 are the inlets (front left, front right, rear left, rear right), 4 to 7 the outlets in the same order,
// 8 and 9 the isolation valves (USV) of the front and the rear circuit, 10 and 11 their suction valves (HSV). The
// ASIC regulates the current of the inlets and the USVs (current_regulator.h); the others it switches. A coil's drive:
//   off                     its current decays fast through the driver's active clamp
//   on, regulated           its regulator's response
//   on, switched            the full rail; an HSV with a level only until its current has reached that, then held there
//   on, the rail without voltage   what is left decays through the freewheel diode
//
// Between two changes of the drive the current is integrated exactly. An armature pulls in above its coil's
// pull_in_amps and drops out below drop_out_amps; the time it takes to travel is not modelled.
// docs/sims/mk60e5-valves.md has the measurements that the parameters come from.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "mk60e5/board/coil_current.h"
#include "mk60e5/board/current_regulator.h"

namespace sim::mk60e5 {

enum class CoilFault : uint8_t {
    None = 0,
    Open = 1,   // no current, whatever the drive
    Short = 2,  // the low side shorted: the full rail, whatever the drive
};

inline constexpr double kDriverClampVolts = 40;      // switches a coil off fast
inline constexpr double kFreewheelDiodeVolts = 0.7;  // the path of a coil whose driver is on

// The resistances contain those of the driver, the relay and the harness: they are the supply's power over the
// current's square. This part of them is on the battery's path only, which the test supply (valve_supply.h) bypasses.
// Fitted: the test supply's level with one outlet conducting.
inline constexpr double kRelayPathOhms = 1.76;
inline constexpr double kMinTestPathOhms = 0.5;  // the least that is left of a coil without it

inline constexpr CoilParams kInletCoil = {
    .ohms = 6.15, .henries = 0.02952, .pull_in_amps = 0.721, .drop_out_amps = 0.37};
inline constexpr CoilParams kIsolationCoil = {
    .ohms = 4.7, .henries = 0.01974, .pull_in_amps = 0.9, .drop_out_amps = 0.45};
inline constexpr CoilParams kOutletCoil = {.ohms = 6.26,
                                           .henries = 0.0407,
                                           .pull_in_amps = 0.35,
                                           .drop_out_amps = 0.175,
                                           .early_henries = 0.00939,
                                           .early_until_amps = 0.2};
inline constexpr CoilParams kSuctionCoil = {
    .ohms = 4.64, .henries = 0.0246, .pull_in_amps = 0.9, .drop_out_amps = 0.21};

// One solenoid's state and what accumulated since it was last taken. (A snapshot takes the bytes: no padding.)
struct Coil {
    double amps = 0;
    double resistance_scale = 1;  // the copper's, by its temperature (thermal.h)
    double series_ohms = 0;       // of a bad connection
    double sum_amp_seconds = 0;
    double sum_pulled_in_seconds = 0;
    double sum_amp_squared_seconds = 0;
    RegulatorState regulator;  // a switched coil uses the phases Off, Rise and Steady (held at its level)
    bool pulled_in = false;
    CoilFault fault = CoilFault::None;
    std::array<uint8_t, 6> unused = {};

    double ohms(const CoilParams& type) const {
        return type.ohms * resistance_scale + series_ohms;
    }
};

class SolenoidBank {
   public:
    static constexpr int kCount = 12;
    static constexpr bool regulated(int valve) {
        return valve < 4 || valve == 8 || valve == 9;
    }

    struct Drive {
        bool enable = false;
        double target_amps = 0;  // the setpoint; an HSV's level (0: none)
        bool configured = true;  // a regulated coil's regulator is configured
    };
    using Drives = std::array<Drive, kCount>;

    double rail_volts = kRailVolts;
    double clamp_volts = kDriverClampVolts;
    double diode_volts = kFreewheelDiodeVolts;
    CoilParams inlet = kInletCoil;
    CoilParams isolation = kIsolationCoil;
    CoilParams outlet = kOutletCoil;
    CoilParams suction = kSuctionCoil;
    RegulatorParams inlet_regulator = kInletRegulator;
    RegulatorParams isolation_regulator = kIsolationRegulator;  // the rear circuit's
    RegulatorParams front_isolation_regulator = kFrontIsolationRegulator;

    const CoilParams& params(int valve) const;
    const RegulatorParams& regulator(int valve) const;

    double amps(int valve) const {
        return at(valve).amps;
    }
    std::array<double, kCount> currents() const;
    // What a regulated valve's read-back shows: its current, or while its drive is stopped (RegulatorPhase::FallWait)
    // the last one before.
    double readback_amps(int valve) const;
    bool pulled_in(int valve) const {
        return at(valve).pulled_in;
    }
    RegulatorPhase phase(int valve) const {
        return at(valve).regulator.phase;
    }

    CoilFault fault(int valve) const {
        return at(valve).fault;
    }
    void set_fault(int valve, CoilFault fault) {
        at(valve).fault = fault;
    }
    double series_ohms(int valve) const {
        return at(valve).series_ohms;
    }
    void set_series_ohms(int valve, double ohms) {
        at(valve).series_ohms = ohms;
    }
    double resistance_scale(int valve) const {
        return at(valve).resistance_scale;
    }
    void set_resistance_scale(int valve, double scale) {
        at(valve).resistance_scale = scale;
    }

    // `dt` seconds with these drives and the valve rail at `volts`.
    void advance(double dt, const Drives& drives, double volts);
    // ... at rail_volts, or without any.
    void advance(double dt, const Drives& drives, bool rail_present) {
        advance(dt, drives, rail_present ? rail_volts : 0.0);
    }

    // What the conducting coils load the open rail with, in siemens.
    double conductance(const Drives& drives) const;

    // Since the last take_means().
    struct StepMean {
        std::array<double, kCount> amps;
        std::array<double, kCount> pulled_in_fraction;  // of the time
    };
    StepMean take_means();

    // Each coil's RMS current since the last call, the current now if no time has passed: what heats the coil and its
    // driver.
    std::array<double, kCount> take_rms_currents();

    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);

   private:
    Coil& at(int valve) {
        return coils_[size_t(valve)];
    }
    const Coil& at(int valve) const {
        return coils_[size_t(valve)];
    }
    void advance_coil(int valve, double dt, const Drive& drive, double volts);

    std::array<Coil, kCount> coils_ = {};
    double mean_seconds_ = 0;  // since the last take_means()
    double rms_seconds_ = 0;   // since the last take_rms_currents()
};

}  // namespace sim::mk60e5
