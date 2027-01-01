#include "mk60e5/board/valves.h"

#include <algorithm>
#include <string>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "mk60e5/board/safety_monitor.h"

namespace sim::mk60e5 {

using common::get_value;
using common::put_value;

namespace {

// Right after the write that requests the test supply the valve drivers are still held, in the next 1 ms sample they
// are not. When in between is not measured: taken as the relay's pick-up.
constexpr double kTestSupplyReleaseSeconds = 0.0005;

// The relay port's commands whose effect is known (relay_port.h), a bit each.
constexpr uint16_t kKnownRelayCommands = 1u << 0x0 | 1u << 0x7 | 1u << 0x9 | 1u << 0xB | 1u << 0xD | 1u << 0xF;

}  // namespace

// ---------------------------------------------------------------------- fault points

bool apply_effect(CoilState& coil, const common::Effect& effect, const common::FaultContext&) {
    if (effect.kind == common::EffectKind::Open) {
        coil.fault = CoilFault::Open;
        return true;
    }
    if (effect.kind != common::EffectKind::Named) {
        return false;
    }

    switch (effect.named_effect<CoilEffect>()) {
        case CoilEffect::Short: coil.fault = CoilFault::Short; return true;
        case CoilEffect::Resistance: coil.series_ohms += effect.value; return true;
    }
    return false;
}

bool apply_effect(RelayFault& contact, const common::Effect& effect, const common::FaultContext&) {
    if (effect.kind == common::EffectKind::Open) {
        contact = RelayFault::StuckOpen;
        return true;
    }
    if (effect.kind == common::EffectKind::Stuck) {
        contact = RelayFault::StuckClosed;
        return true;
    }
    return false;
}

bool apply_effect(PumpFault& pump, const common::Effect& effect, const common::FaultContext&) {
    if (effect.kind != common::EffectKind::Named) {
        return false;
    }

    switch (effect.named_effect<PumpEffect>()) {
        case PumpEffect::Stall: pump = PumpFault::Stall; return true;
        case PumpEffect::Short: pump = PumpFault::Short; return true;
        case PumpEffect::RunOn: pump = PumpFault::RunOn; return true;
        case PumpEffect::Open: pump = PumpFault::Open; return true;
    }
    return false;
}

Valves::Valves(const common::FaultSite& site)
    : Timed("valves"),
      coil_faults_{coil_fault(site, 0), coil_fault(site, 1), coil_fault(site, 2),  coil_fault(site, 3),
                   coil_fault(site, 4), coil_fault(site, 5), coil_fault(site, 6),  coil_fault(site, 7),
                   coil_fault(site, 8), coil_fault(site, 9), coil_fault(site, 10), coil_fault(site, 11)},
      relay_fault_(site, "relay", "the fail-safe relay's contact: open (stays open) or stuck (stays closed)",
                   "open, stuck", RelayFault::None,
                   [this](int, const RelayFault& contact) { set_relay_fault(contact); }),
      pump_fault_(site, "pump",
                  "the pump motor or its stage: rotor locked, terminals shorted, switch shorted, motor not connected",
                  "stall, short, run_on, disconnected", PumpFault::Ok,
                  [this](int, const PumpFault& pump) { set_pump_fault(pump); }) {
    for (common::FaultPoint<CoilState>& coil : coil_faults_) {
        coil.name_effects(kCoilEffects);
    }
    pump_fault_.name_effects(kPumpEffects);
}

common::FaultPoint<CoilState> Valves::coil_fault(const common::FaultSite& site, int valve) {
    return common::FaultPoint<CoilState>(
        site, "coil[" + std::to_string(valve) + "]",
        "solenoid " + std::to_string(valve) + "'s winding: open, shorted, or a resistance in series (value: ohms)",
        "open, short, resistance", CoilState{}, [this, valve](int, const CoilState& coil) {
            set_coil_fault(valve, coil.fault);
            set_coil_series_ohms(valve, coil.series_ohms);
        });
}

void Valves::set_relay_fault(RelayFault fault) {
    if (fault != supply_.fault) {
        integrate_to_now();
        supply_.fault = fault;
    }
}

void Valves::set_coil_fault(int valve, CoilFault fault) {
    if (fault != coils_.fault(valve)) {
        integrate_to_now();
        coils_.set_fault(valve, fault);
    }
}

void Valves::set_coil_series_ohms(int valve, double ohms) {
    if (ohms != coils_.series_ohms(valve)) {
        integrate_to_now();
        coils_.set_series_ohms(valve, ohms);
    }
}

void Valves::set_pump_fault(PumpFault fault) {
    if (fault != pump_.fault()) {
        integrate_to_now();
        advance_pump();
        pump_.set_fault(fault);
    }
}

// ---------------------------------------------------------------------- inputs

void Valves::connect_monitor(SafetyMonitor* monitor) {
    monitor_ = monitor;
    if (monitor_ != nullptr) {
        monitor_->before_change = [this] {
            integrate_to_now();
            advance_pump();
        };
    }
}

void Valves::connect_latch(common::Net<uint16_t>& pattern) {
    pattern.listen([this](uint16_t value, uint64_t) { on_latch(value); });
}

void Valves::connect_rail(common::Net<double>& battery_volts) {
    battery_volts.listen([this](double volts, uint64_t) { on_battery(volts); });
}

void Valves::on_latch(uint16_t pattern) {
    integrate_to_now();
    const unsigned held = inputs_.latch_pattern;
    for (size_t bit = 0; bit < kLatchBits; bit++) {
        const unsigned mask = 1u << bit;
        if (((held | pattern) & mask) != 0) {
            inputs_.last_latched[bit] = clock_.now();
        }
        if ((pattern & ~held & mask) != 0) {
            inputs_.latched_since[bit] = clock_.now();
        }
    }
    inputs_.latch_pattern = pattern;

    if (command_observer_) {
        command_observer_({.kind = ValveCommand::Kind::Latch, .t = clock_.seconds(), .pattern = pattern});
    }
}

void Valves::on_battery(double volts) {
    if (volts != supply_.battery_volts) {
        integrate_to_now();
        advance_pump();
        supply_.battery_volts = volts;
    }
}

void Valves::output_written(uint16_t value) {
    if ((value & OutputControl::kRearmBit) != 0) {
        status_.rearm(track_to_now());
    }
}

void Valves::set_output_control(OutputControl control) {
    integrate_to_now();
    inputs_.control = control;
    inputs_.test_supply.set(control.test_supply, present());
}

bool Valves::test_supply_releases_drivers() const {
    return inputs_.test_supply.high && present() - inputs_.test_supply.since >= ticks(kTestSupplyReleaseSeconds);
}

void Valves::set_setpoint(int valve, uint8_t count) {
    integrate_to_now();
    const double amps = counts_to_amps(count);
    inputs_.target_amps[size_t(valve)] = amps;
    if (command_observer_) {
        command_observer_({.kind = ValveCommand::Kind::Setpoint, .t = clock_.seconds(), .valve = valve, .amps = amps});
    }
}

void Valves::set_suction_level(int valve, double amps) {
    double& level = inputs_.target_amps[size_t(valve)];
    if (amps != level) {
        integrate_to_now();
        level = amps;
    }
}

void Valves::set_regulators_configured(uint16_t valves) {
    if (valves != inputs_.regulators_configured) {
        integrate_to_now();
        inputs_.regulators_configured = valves;
    }
}

void Valves::set_relay_unanswered_filter(bool slow) {
    integrate_to_now();
    status_.set_unanswered_filter(slow);
}

bool Valves::latched_lately(uint32_t bit, double seconds) const {
    const uint64_t last = last_latched(bit);
    return ((inputs_.latch_pattern >> bit) & 1) != 0 || (last != kNever && clock_.now() - last <= ticks(seconds));
}

// ---------------------------------------------------------------------- the relay port

// A driver that shuts under a relay request: the relay stays open until the request is re-armed.
template <class Change>
void Valves::change_relay_port(Change change) {
    integrate_to_now();
    const bool was_open = relay_port_.open();
    change(relay_port_);
    if (was_open && !relay_port_.open() && inputs_.control.relay_request) {
        status_.disarm_request();
    }
}

void Valves::relay_command(uint8_t command) {
    if (((kKnownRelayCommands >> command) & 1) == 0) {
        static model_gap::Once<1u << RelayDriverPort::kCommandBits> unknown_command;
        model_gap::warn(unknown_command, command, "valves: relay driver command 0x{:x}, effect unknown: ignored",
                        command);
    }
    change_relay_port([command](RelayDriverPort& port) { port.take(command); });
}

void Valves::relay_clock(bool level) {
    change_relay_port([level](RelayDriverPort& port) { port.clock = level; });
}

void Valves::relay_port_clock(bool clock, bool data) {
    relay_clock(clock);
    if (!clock) {
        return;
    }

    if (const auto command = relay_port_.shift_in(data)) {
        relay_command(*command);
        if (on_relay_command) {
            on_relay_command(*command);
        }
    }
}

// ---------------------------------------------------------------------- the supply

void Valves::power_lost() {
    integrate_to_now();
    inputs_.control = {};
    inputs_.target_amps.fill(0);
    inputs_.regulators_configured = 0;
    inputs_.test_supply = {};
    relay_port_ = {};
    status_.power_lost();
}

void Valves::power_on(uint64_t now) {
    integrate_to_now();
    supply_.start_conversions(now);
}

// ---------------------------------------------------------------------- the integration

bool Valves::monitor_enabled(uint64_t t) const {
    return monitor_ == nullptr || monitor_->enabled(t);
}

// `until`, or if the monitor's enable, on at `from`, ends before: the first tick without it.
uint64_t Valves::until_enable_ends(uint64_t from, uint64_t until) const {
    if (monitor_ == nullptr) {
        return until;
    }
    const uint64_t last = monitor_->enable_ends();
    return last >= from && last < until ? last + 1 : until;
}

void Valves::integrate_to_now() {
    if (clock_.connected()) {
        integrate_to(present());
    }
}

void Valves::integrate_to(uint64_t until) {
    const uint64_t hz = clock_.hz();
    while (integrated_to_ < until) {
        const uint64_t from = integrated_to_;
        const bool enabled = monitor_enabled(from);
        const bool energise = inputs_.control.relay_request && enabled && relay_port_.open() && status_.relay_allowed();
        supply_.drive(energise, from, hz);

        // The drive is constant until the contact moves or the monitor's enable ends.
        uint64_t to = until;
        if (supply_.contact_moves_at() > from) {
            to = std::min(to, supply_.contact_moves_at());
        }
        if (enabled) {
            to = until_enable_ends(from, to);
        }

        const SolenoidBank::Drives drives = drives_at(from);
        const double load = coils_.conductance(drives);
        const double dt = double(to - from) / double(hz);
        track(from, load);
        supply_.advance_adc(from, to, hz, inputs_.control.test_supply, load);
        coils_.advance(dt, drives, supply_.advance(dt, inputs_.control.test_supply, load));
        integrated_to_ = to;
        status_.settle(to);
        supply_.settle_contact(to);
    }
}

// The transistor of the valve's driver is told to conduct. A regulated valve's needs a setpoint: measured, an inlet
// latched without one draws nothing and its output reads as off.
bool Valves::driver_on(int valve) const {
    const ValveWiring& wiring = kValveWiring[size_t(valve)];
    const bool latched = (inputs_.latch_pattern & wiring.latch_bit) != 0;
    return latched && (wiring.setpoint_register == 0 || inputs_.target_amps[size_t(valve)] > 0);
}

SolenoidBank::Drives Valves::drives_at(uint64_t t) const {
    const bool enabled = monitor_enabled(t) && !thermal_.die_shutdown;
    SolenoidBank::Drives drives;
    for (int valve = 0; valve < SolenoidBank::kCount; valve++) {
        drives[size_t(valve)] = {.enable = enabled && driver_on(valve),
                                 .target_amps = inputs_.target_amps[size_t(valve)],
                                 .configured = ((inputs_.regulators_configured >> valve) & 1) != 0};
    }
    return drives;
}

// The conditions of the stage's status from `t` on, `load` the coils' conductance.
void Valves::track(uint64_t t, double load) {
    const OutputControl& control = inputs_.control;
    const bool open = !supply_.closed();
    const bool pump_supplied =
        control.pump_enable && monitor_enabled(t) && !thermal_.stage_shutdown && pump_.fault() != PumpFault::Open;
    status_.track({.unanswered = control.relay_request && relay_port_.shut && open,
                   .loaded = control.test_supply && open && load > 0,
                   .open_load = control.pump_drive && !pump_supplied,
                   .pump_current = pump_driven_at(t)},
                  t);
}

uint64_t Valves::track_to_now() {
    integrate_to_now();
    const uint64_t now = present();
    track(now, coils_.conductance(drives_at(now)));
    return now;
}

// ---------------------------------------------------------------------- what the ASIC and the latch read

bool Valves::relay_request_unanswered() {
    return status_.relay_unanswered(track_to_now());
}

bool Valves::pump_open_load() {
    return status_.pump_open_load(track_to_now());
}

bool Valves::pump_conducting() {
    return status_.pump_conducting(track_to_now());
}

bool Valves::test_supply_loaded() {
    return status_.test_supply_loaded(track_to_now());
}

bool Valves::test_supply_loaded_lately() {
    return status_.test_supply_loaded_lately(track_to_now());
}

// A transistor that is on pulls its output low whether or not the coil carries current, so an open coil reads as a
// sound one. Not measured: how a shorted coil reads (here as its drive), and what the monitor's enable does to the
// read-back (here nothing).
Valves::OutputFeedback Valves::output_feedback() {
    integrate_to_now();
    OutputFeedback feedback{.rail_up = !supply_.low()};
    for (int valve = 0; valve < SolenoidBank::kCount; valve++) {
        if (driver_on(valve)) {
            feedback.conducting |= kValveWiring[size_t(valve)].latch_bit;
        }
    }
    return feedback;
}

SolenoidBank::StepMean Valves::take_step_means() {
    integrate_to_now();
    return coils_.take_means();
}

// ---------------------------------------------------------------------- the pump

bool Valves::pump_driven_at(uint64_t t) const {
    const bool commanded =
        inputs_.control.pump_drive && inputs_.control.pump_enable && monitor_enabled(t) && !thermal_.stage_shutdown;
    return (commanded || pump_.fault() == PumpFault::RunOn) && pump_.fault() != PumpFault::Open;
}

bool Valves::pump_driven() const {
    return pump_driven_at(present());
}

double Valves::advance_pump() {
    if (!clock_.connected()) {
        return 0;
    }

    const uint64_t now = present();
    while (pump_integrated_to_ < now) {
        const uint64_t from = pump_integrated_to_;
        const bool driven = pump_driven_at(from);
        const uint64_t to = driven ? until_enable_ends(from, now) : now;
        pump_.advance(driven, supply_.battery_volts, double(to - from) / double(clock_.hz()));
        pump_integrated_to_ = to;
    }
    return pump_.speed();
}

double Valves::pump_amps() const {
    return pump_.amps(pump_driven(), supply_.battery_volts);
}

double Valves::pump_terminal_volts() {
    advance_pump();
    return pump_.terminal_volts(pump_driven(), supply_.battery_volts);
}

double Valves::pump_terminal_filtered_volts() {
    advance_pump();
    return pump_.filtered_volts();
}

// ---------------------------------------------------------------------- temperatures

void Valves::start_thermal(double ambient_c) {
    // The heat counts from here on.
    integrate_to_now();
    advance_pump();
    coils_.take_rms_currents();
    pump_.take_rms_amps(0);
    thermal_.start(ambient_c);
}

void Valves::thermal_step(double dt) {
    if (!thermal_.active) {
        return;
    }

    integrate_to_now();
    advance_pump();
    thermal_.step(dt, coils_.take_rms_currents(), pump_.take_rms_amps(pump_amps()), coils_);
}

// ---------------------------------------------------------------------- snapshot

void Valves::save(std::vector<uint8_t>& out) const {
    put_value(out, inputs_);
    put_value(out, relay_port_);
    supply_.save(out);
    coils_.save(out);
    status_.save(out);
    put_value(out, pump_.state());
    put_value(out, thermal_);
    put_value(out, integrated_to_);
    put_value(out, pump_integrated_to_);
}

void Valves::load(const uint8_t*& in) {
    get_value(in, inputs_);
    get_value(in, relay_port_);
    supply_.load(in);
    coils_.load(in);
    status_.load(in);
    PumpMotor::State pump;
    get_value(in, pump);
    pump_.restore(pump);
    get_value(in, thermal_);
    get_value(in, integrated_to_);
    get_value(in, pump_integrated_to_);
}

}  // namespace sim::mk60e5
