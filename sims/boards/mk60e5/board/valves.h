// The electrical loads behind the ASIC's drivers: the fail-safe relay and the valve rail, the twelve solenoids, the
// pump motor, and the temperatures of the coils, the driver die and the pump stage.
//
// The ASIC (asic.h) has the registers and tells this unit what is in them; the valve latch, the battery and the safety
// monitor's enable come over their own connections, the relay's commands from the microcontroller's port.
//
// Everything is integrated lazily, up to the present, before an input changes and when somebody looks. So each piece
// of the integration has a constant drive. The present is the machine's time, but the time of the step while a
// stimulus sets its inputs (begin_input_step).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

#include "common/clock.h"
#include "common/common.h"
#include "common/faults.h"
#include "common/net.h"
#include "common/timed.h"
#include "mk60e5/board/coil.h"
#include "mk60e5/board/pump_motor.h"
#include "mk60e5/board/relay_port.h"
#include "mk60e5/board/stage_status.h"
#include "mk60e5/board/thermal.h"
#include "mk60e5/board/valve_supply.h"

namespace sim::mk60e5 {

class SafetyMonitor;

// The ASIC's output control, register 0x2F0 as written. (A snapshot takes the bytes: no padding.)
struct OutputControl {
    static constexpr uint16_t kRelayRequestBit = 1u << 0;
    static constexpr uint16_t kPumpDriveBit = 1u << 2;
    static constexpr uint16_t kTestSupplyBit = 1u << 3;
    static constexpr uint16_t kRearmBit = 1u << 5;  // takes an unanswered relay request back (stage_status.h)
    static constexpr uint16_t kPumpEnableBit = 1u << 7;

    bool relay_request = false;
    bool pump_drive = false;  // the motor is driven with this and pump_enable only: measured
    bool test_supply = false;
    bool pump_enable = false;

    static constexpr OutputControl decode(uint16_t value) {
        return {.relay_request = (value & kRelayRequestBit) != 0,
                .pump_drive = (value & kPumpDriveBit) != 0,
                .test_supply = (value & kTestSupplyBit) != 0,
                .pump_enable = (value & kPumpEnableBit) != 0};
    }
};

// What drives each solenoid: its bit of the valve latch, and its setpoint register in the ASIC (0: it is switched).
struct ValveWiring {
    uint16_t latch_bit;
    uint16_t setpoint_register;
};
inline constexpr std::array<ValveWiring, SolenoidBank::kCount> kValveWiring = {{
    // inlets: front left, front right, rear left, rear right
    {0x008, 0x128},
    {0x004, 0x120},
    {0x040, 0x140},
    {0x080, 0x148},
    // outlets
    {0x400, 0},
    {0x200, 0},
    {0x100, 0},
    {0x800, 0},
    // USVs: front circuit, rear circuit
    {0x002, 0x118},
    {0x010, 0x130},
    // HSVs
    {0x001, 0},
    {0x020, 0},
}};

// What a fault does to a solenoid's winding.
struct CoilState {
    CoilFault fault = CoilFault::None;
    double series_ohms = 0;
};
enum class CoilEffect : uint8_t { Short, Resistance };
inline constexpr common::NamedEffect kCoilEffects[] = {common::named("short", CoilEffect::Short),
                                                       common::named("resistance", CoilEffect::Resistance)};
bool apply_effect(CoilState& coil, const common::Effect& effect, const common::FaultContext& context);

bool apply_effect(RelayFault& contact, const common::Effect& effect, const common::FaultContext& context);

enum class PumpEffect : uint8_t { Stall, Short, RunOn, Open };
inline constexpr common::NamedEffect kPumpEffects[] = {
    common::named("stall", PumpEffect::Stall), common::named("short", PumpEffect::Short),
    common::named("run_on", PumpEffect::RunOn), common::named("disconnected", PumpEffect::Open)};
bool apply_effect(PumpFault& pump, const common::Effect& effect, const common::FaultContext& context);

// What the valve drivers were told, for an observer that must not miss a pulse between two samples.
struct ValveCommand {
    enum class Kind : uint8_t { Setpoint, Latch };

    Kind kind = Kind::Setpoint;
    double t = 0;          // seconds
    int valve = 0;         // Setpoint
    double amps = 0;       // Setpoint
    uint16_t pattern = 0;  // Latch: the new one
};

class Valves : public common::Timed {
   public:
    // `site`: where the fault points register (.coil[n], .relay, .pump).
    explicit Valves(const common::FaultSite& site = {});

    common::FaultPointBase& coil_point(int valve) {
        return coil_faults_.at(size_t(valve));
    }
    common::FaultPointBase& relay_point() {
        return relay_fault_;
    }
    common::FaultPointBase& pump_point() {
        return pump_fault_;
    }

    // ---- wiring
    // Without a clock no time passes.
    void connect_clock(common::Clock clock) {
        clock_ = std::move(clock);
    }
    // Its enable output: of the relay, the valve drivers and the pump. None: as if always enabled.
    void connect_monitor(SafetyMonitor* monitor);
    void connect_latch(common::Net<uint16_t>& pattern);
    void connect_rail(common::Net<double>& battery_volts);
    // Called at every command from now on, in place of the last observer. Empty: none.
    void observe_commands(std::function<void(const ValveCommand&)> observer) {
        command_observer_ = std::move(observer);
    }

    // ---- what the ASIC tells
    void set_output_control(OutputControl control);
    // The value written to the output control, before set_output_control().
    void output_written(uint16_t value);
    // A regulated valve's setpoint, in counts of 400/51 mA.
    void set_setpoint(int valve, uint8_t count);
    // An HSV's current level, in amps. 0: none, the coil full on.
    void set_suction_level(int valve, double amps);
    // Bit n: the regulator of valve n is configured.
    static constexpr uint16_t kRegulatedValves = 0x30F;
    void set_regulators_configured(uint16_t valves);
    uint16_t regulators_configured() const {
        return inputs_.regulators_configured;
    }
    void set_rail_adc_period(double seconds) {
        supply_.adc_conversion_seconds = seconds;
    }
    void set_open_load_filter(bool slow) {
        status_.set_open_load_filter(slow);
    }
    void set_relay_unanswered_filter(bool slow);

    // ---- the relay driver's command port
    // Its clock line changed, with the data line's level.
    void relay_port_clock(bool clock, bool data);
    void relay_clock(bool level);
    void relay_command(uint8_t command);
    // Every complete command, after it took effect.
    std::function<void(uint8_t command)> on_relay_command;

    // ---- the supply
    // Lost: what the ASIC's registers and the relay port hold is gone.
    void power_lost();
    // Back: the rail's ADC starts converting.
    void power_on(uint64_t now);

    // ---- time
    void integrate_to_now();
    // From here to end_input_step() the present is `at`. What was already integrated past it stays there.
    void begin_input_step(uint64_t at) {
        input_time_ = at;
    }
    void end_input_step() {
        input_time_ = kNever;
    }

    // ---- faults
    void set_relay_fault(RelayFault fault);
    RelayFault relay_fault() const {
        return supply_.fault;
    }
    void set_coil_fault(int valve, CoilFault fault);
    void set_coil_series_ohms(int valve, double ohms);
    void set_pump_fault(PumpFault fault);
    PumpFault pump_fault() const {
        return pump_.fault();
    }

    // ---- the relay and the rail
    const ValveSupply& supply() const {
        return supply_;
    }
    double rail_volts() const {
        return supply_.rail_volts();
    }
    uint16_t rail_adc() const {
        return supply_.adc();
    }
    bool rail_low() const {
        return supply_.low();
    }
    bool relay_coil_energised() const {
        return supply_.coil_energised();
    }
    bool relay_closed() const {
        return supply_.closed();
    }
    // The relay's driver has been opened by a release (relay_port.h).
    bool stage_enabled() const {
        return !relay_port_.shut;
    }
    bool test_supply_on() const {
        return inputs_.control.test_supply;
    }
    // The test supply has been on for long enough to release the valve drivers (SafetyMonitor::release_drivers).
    bool test_supply_releases_drivers() const;

    // ---- the bits of register 0x2F0 (stage_status.h), now
    bool relay_request_unanswered();
    bool pump_open_load();
    bool pump_conducting();
    bool test_supply_loaded();
    bool test_supply_loaded_lately();

    // ---- the valve latch
    // What its read-back sees: whether the rail is up, and the latch bits whose output conducts.
    struct OutputFeedback {
        bool rail_up = true;
        uint16_t conducting = 0;
    };
    OutputFeedback output_feedback();
    uint16_t latch_pattern() const {
        return inputs_.latch_pattern;
    }
    // Whether the bit is set, or was within `seconds`.
    bool latched_lately(uint32_t bit, double seconds) const;
    // When it was last set, and when it last rose; kNever if never.
    uint64_t last_latched(uint32_t bit) const {
        return inputs_.last_latched[bit];
    }
    uint64_t latched_since(uint32_t bit) const {
        return inputs_.latched_since[bit];
    }

    // ---- the solenoids
    const SolenoidBank& coils() const {
        return coils_;
    }
    double coil_amps(int valve) const {
        return coils_.amps(valve);
    }
    double readback_amps(int valve) const {
        return coils_.readback_amps(valve);
    }
    bool coil_pulled_in(int valve) const {
        return coils_.pulled_in(valve);
    }
    // Of each coil since the last call.
    SolenoidBank::StepMean take_step_means();

    // ---- the pump
    // Brings the motor up to now and returns its speed, 0 to 1.
    double advance_pump();
    double pump_speed() const {  // as of the last advance_pump()
        return pump_.speed();
    }
    double pump_amps() const;
    bool pump_driven() const;
    double pump_terminal_volts();
    double pump_terminal_filtered_volts();  // as the ASIC's register 0x098 reads it

    // ---- temperatures: off until started
    void start_thermal(double ambient_c);
    bool thermal_active() const {
        return thermal_.active;
    }
    // A step of `dt` seconds with the currents since the last one.
    void thermal_step(double dt);
    const Thermal& thermal() const {
        return thermal_;
    }
    double coil_temp_c(int valve) const {
        return thermal_.coil_temp_c[size_t(valve)];
    }
    double die_temp_c() const {
        return thermal_.die_temp_c;
    }
    double pump_stage_temp_c() const {
        return thermal_.stage_temp_c;
    }
    bool die_shutdown() const {
        return thermal_.die_shutdown;
    }
    bool pump_stage_shutdown() const {
        return thermal_.stage_shutdown;
    }

    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    static constexpr size_t kLatchBits = 16;
    static constexpr std::array<uint64_t, kLatchBits> never() {
        std::array<uint64_t, kLatchBits> times{};
        times.fill(kNever);
        return times;
    }
    // As last told. (A snapshot takes the bytes: no padding.)
    struct Inputs {
        std::array<double, SolenoidBank::kCount> target_amps = {};  // a setpoint, or an HSV's level
        std::array<uint64_t, kLatchBits> last_latched = never();
        std::array<uint64_t, kLatchBits> latched_since = never();
        TimedLevel test_supply;
        OutputControl control;
        uint16_t regulators_configured = 0;
        uint16_t latch_pattern = 0;
    };

    uint64_t present() const {
        return input_time_ != kNever ? input_time_ : clock_.now();
    }
    uint64_t ticks(double seconds) const {
        return uint64_t(seconds * double(clock_.hz()));
    }
    void integrate_to(uint64_t until);
    uint64_t track_to_now();
    void track(uint64_t t, double load);
    bool monitor_enabled(uint64_t t) const;
    uint64_t until_enable_ends(uint64_t from, uint64_t until) const;
    bool driver_on(int valve) const;
    SolenoidBank::Drives drives_at(uint64_t t) const;
    bool pump_driven_at(uint64_t t) const;
    void on_latch(uint16_t pattern);
    void on_battery(double volts);
    template <class Change>
    void change_relay_port(Change change);
    common::FaultPoint<CoilState> coil_fault(const common::FaultSite& site, int valve);

    common::Clock clock_;
    uint64_t input_time_ = kNever;  // only during an input step: not in a snapshot
    SafetyMonitor* monitor_ = nullptr;
    std::function<void(const ValveCommand&)> command_observer_;

    Inputs inputs_;
    RelayDriverPort relay_port_;
    ValveSupply supply_;
    SolenoidBank coils_;
    StageStatus status_{clock_};
    PumpMotor pump_;
    Thermal thermal_;
    uint64_t integrated_to_ = 0;       // the rail and the coils
    uint64_t pump_integrated_to_ = 0;  // the pump

    std::array<common::FaultPoint<CoilState>, SolenoidBank::kCount> coil_faults_;
    common::FaultPoint<RelayFault> relay_fault_;
    common::FaultPoint<PumpFault> pump_fault_;
};

}  // namespace sim::mk60e5
