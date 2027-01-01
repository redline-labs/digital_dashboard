// The valve and sensor ASIC, on SPI select 5 with frames of 10 bits: the registers of the valve drivers, the read-backs
// of their currents, the ADC of the pressure sensors and the supplies, the wheel sensors' status, and the CAN
// transceivers. docs/sims/mk60e5-asic.md has the register map.
//
// A frame is an address word (the register's address, bit 2 set for a write) or the data word that follows a write's. A
// reply belongs to the frame before: the register that one addressed, 0 after a data word. The first reply of a select
// is the status word:
//   9, 7, 2   the safety monitor's (safety_monitor.h)
//   8         the valve drivers are held: until, with the monitor running, the relay closes or the test supply is on
//   6         the monitor does not run
//   5         always
// Within a select, register 0 reads 0.
//
// A register reads what its entry in asic_registers.h says, but for those that this answers from its loads (valves.h)
// or from a level that the board gives it (set_fixed_register: an ADC channel, a sensor's status).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <utility>
#include <vector>

#include "common/clock.h"
#include "common/common.h"
#include "common/faults.h"
#include "common/net.h"
#include "mk60e5/board/asic_registers.h"
#include "mk60e5/board/driver_sense.h"
#include "mk60e5/board/pressure_test.h"
#include "mk60e5/board/valves.h"
#include "sc560002/spi_chip.h"

namespace sim::mk60e5 {

class SafetyMonitor;

// The bits of a register's reply that a fault holds, and their level.
struct ReadForce {
    uint16_t mask = 0;
    uint16_t value = 0;
};
bool apply_effect(ReadForce& forced, const common::Effect& effect, const common::FaultContext& context);

class Asic : public sc560002::SpiSlave {
   public:
    static constexpr size_t kRegisterCount = asic_reg::kCount;
    // The battery's ADC channel: 55.9 counts per volt without an offset, from 9 to 16 V.
    static constexpr double kAdcVolts = 1.0 / 55.9;
    // Measured between 17.51 and 17.76 V.
    static constexpr double kOverVoltageVolts = 17.635;
    // The wheel sensors' status: front left, front right, rear left, rear right. Bit 3: the direction is valid, bit 4:
    // the direction.
    static constexpr std::array<uint32_t, 4> kWssStatusReg = {0x2A0, 0x2B0, 0x2B8, 0x2A8};

    // `site`: where the fault points register (.reg, .status).
    explicit Asic(const common::FaultSite& site = {});

    common::FaultPointBase& register_point() {
        return read_fault_;
    }
    common::FaultPointBase& status_point() {
        return status_fault_;
    }

    // ---- wiring
    void connect_clock(common::Clock clock) {
        clock_ = std::move(clock);
    }
    // None: the status word is set_status()'s.
    void connect_monitor(SafetyMonitor* monitor);
    SafetyMonitor* monitor() const {
        return monitor_;
    }
    void connect_valves(Valves* valves) {
        valves_ = valves;
    }
    // On while register 0x248 enables them: both of them together.
    common::Net<bool>& can_transceivers() {
        return can_transceivers_;
    }
    // Every write: the register's index (its address >> 3) and the data word.
    std::function<void(uint32_t index, uint16_t value)> on_write;

    // ---- the supply
    void on_ignition(bool on);
    void on_battery(double volts);
    // Lost: the registers are back at power-up.
    void power_reset();
    // Back: everything that runs by itself (the pressure sensors' test, the converters, a level sequence) starts now.
    void power_on(uint64_t now);

    // ---- the select and its frames
    const char* name() const override {
        return "asic";
    }
    void begin() override;
    uint32_t xfer(uint32_t word, unsigned bits) override;
    uint16_t status_now();
    uint16_t status() const {
        return status_;
    }
    void set_status(uint16_t value) {
        status_ = value;
    }

    // ---- the registers, by index
    // What a write left in it.
    uint16_t register_value(uint32_t idx) const {
        return state_.stored[idx];
    }
    // As a write over the SPI.
    void set_register(uint32_t idx, uint16_t value) {
        write_register(idx, value);
    }
    // A register that reads a level from outside, whatever is written. 0: it has none.
    uint16_t fixed_register(uint32_t idx) const {
        return state_.fixed[idx];
    }
    void set_fixed_register(uint32_t idx, uint16_t value);
    // An ADC channel whose quantity goes from its last value to `value` between two ticks, and stays there. It reads
    // gain_counts * quantity + offset_counts at the time of the read. fixed_register() is the reading at the end.
    void ramp_fixed_register(uint32_t idx, double value, double gain_counts, double offset_counts, uint64_t from_tick,
                             uint64_t to_tick);
    uint16_t ramped_reading(uint32_t idx, uint64_t tick) const;
    // A channel that reads one level after another, for kLevelStepMs each, over and over.
    static constexpr uint64_t kLevelStepMs = 10;
    void set_level_sequence(uint32_t idx, std::vector<uint16_t> levels) {
        level_sequences_[idx] = std::move(levels);
    }

    // What the configuring writes have set (asic_registers.h). (A snapshot takes the bytes: no padding.)
    struct Configuration {
        uint16_t regulators = 0;      // bit n: the regulator of valve n is configured
        uint16_t detuned = 0;         // bit n: ... and detuned
        uint8_t regulator_words = 0;  // bit i: kRegulatorConfiguration[i] is in effect
        uint8_t suction_levels = 0;   // bits 0 and 1: the front and the rear HSV's level was written
        bool adc_period = false;
        bool monitor_reset_delay = false;
        bool monitor_replies = false;
        uint8_t unused = 0;
    };
    const Configuration& configuration() const {
        return state_.configuration;
    }
    // What register 0x2D0 says of a supply at `volts`.
    uint16_t supply_bits(double volts) const;

    // ---- the sensors
    // The registers of the pressure sensors' second outputs, in the order of PressureTest.
    void set_secondary(std::initializer_list<uint32_t> indices);
    using TestPulse = PressureTest;
    const TestPulse& test_pulse() const {
        return test_pulse_;
    }
    void set_test_pulse(const TestPulse& test) {
        test_pulse_ = test;
    }
    // A wheel turns, backwards if negative. At rest its sensor keeps the last direction.
    void wheel_rotation(int wheel, double kmh);
    // Bit n: the sensor of wheel n reads direction 1 when it turns forward. Left and right are mirror images, so by
    // default the right ones do. Not measured.
    void set_wss_forward_high(uint8_t wheels) {
        wss_forward_high_ = wheels;
    }

    // ---- faults
    // Bits held in the reply to reads of a register. `key`: its index, and with (c + 1) << 8 added only while the sense
    // mux selects channel c. Of two on the same key the later decides the bits that both hold.
    void set_read_fault(uint32_t key, uint16_t mask, uint16_t value);
    void clear_read_faults() {
        read_faults_.clear();
    }
    // Bits held in the status word.
    void force_status_bits(uint16_t mask, uint16_t value) {
        status_force_ = {mask, value};
    }

    uint64_t reads() const {
        return reads_;
    }
    uint64_t writes() const {
        return writes_;
    }

    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    uint64_t since_power_on() const {
        const uint64_t now = clock_.now();
        return now > state_.powered_at ? now - state_.powered_at : 0;
    }
    DriverSense::Inputs sense_inputs() const;

    // Writing.
    void take_address(uint32_t word);
    void take_data(uint16_t value);
    void write_register(uint32_t idx, uint16_t value);
    void write_output_control(uint16_t value);
    void configure_regulators(uint32_t address, uint16_t value);
    void load_power_up_registers();
    void soft_reset();
    void set_over_voltage_now(bool over);

    // Reading. `is_read`: the frame before was a read's address, not a write's.
    uint32_t reply_for(uint32_t idx, bool is_read);
    uint32_t level_of(uint32_t idx) const;
    uint32_t pump_motor_counts();
    uint32_t stage_status(bool is_read);
    uint32_t can_enable_status() const;
    uint32_t supply_status(uint32_t level, bool is_read);
    uint32_t apply_read_faults(uint32_t idx, uint32_t reply) const;

    common::Clock clock_;
    SafetyMonitor* monitor_ = nullptr;
    Valves detached_valves_;  // without loads: no time passes there, the rail has no voltage
    Valves* valves_ = &detached_valves_;
    common::Net<bool> can_transceivers_{false};

    // The board's: not in a snapshot.
    TestPulse test_pulse_;
    std::map<uint32_t, size_t> secondary_;  // a second output's register: its sensor
    std::map<uint32_t, std::vector<uint16_t>> level_sequences_;
    uint8_t wss_forward_high_ = 0b1010;
    uint64_t reads_ = 0;
    uint64_t writes_ = 0;

    // (A snapshot takes the bytes: no padding.)
    static constexpr int32_t kNoRegister = -1;
    struct State {
        std::array<uint16_t, kRegisterCount> stored = {};
        std::array<uint16_t, kRegisterCount> fixed = {};
        std::array<bool, kRegisterCount> has_fixed = {};
        uint64_t powered_at = 0;
        uint64_t output_bit4_since = kNever;  // kNever: the output is off
        double battery_volts = kNominalBatteryVolts;
        int32_t addressed = kNoRegister;  // by the last frame
        Configuration configuration;
        uint16_t supply_latched = asic_reg::kSupplyBitsPowerOn;
        bool data_follows = false;  // the last frame was a write's address
        bool first_frame = true;
        bool quiet = false;         // after a soft reset every reply of the select is 0
        bool over_voltage = false;  // latched
        bool over_voltage_now = false;
        bool over_voltage_reported = false;  // by the monitor: the next read of 0x2D0 clears the latch
        std::array<uint8_t, 10> unused = {};
    };
    struct Ramp {
        double from_value = 0;
        double to_value = 0;
        double gain_counts = 0;
        double offset_counts = 0;
        uint64_t from_tick = 0;
        uint64_t to_tick = 0;
    };
    State state_;
    DriverSense sense_;
    std::map<uint32_t, Ramp> ramps_;

    // Set by the fault points.
    std::map<uint32_t, ReadForce> read_faults_;
    uint16_t status_ = 0x300;  // without a monitor
    ReadForce status_force_;
    common::FaultPoint<ReadForce> read_fault_;
    common::FaultPoint<common::StuckBits> status_fault_;
};

// The levels that a healthy board without pressure or speed gives the ASIC's channels, before anything is driven.
void set_asic_power_up_registers(Asic& asic);

}  // namespace sim::mk60e5
