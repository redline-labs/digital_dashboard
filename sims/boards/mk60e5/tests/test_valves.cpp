// The loads as the ASIC's registers and the latch show them: the relay's request and release, the stage's status
// (register 0x2F0), the test supply, the latch's read-back, the fault points.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <vector>

#include "mctest/test.h"
#include "valve_bench.h"

using namespace sim;
using namespace sim::mk60e5;
using namespace sim::mk60e5::test;

namespace {

constexpr uint32_t kIdle = 0x040;  // no pump current
constexpr uint32_t kUnanswered = 0x001;
constexpr uint32_t kOpenLoad = 0x004;
constexpr uint32_t kLoaded = 0x008;
constexpr uint32_t kBit7 = 0x080;  // as written

// The monitor runs; the driver of the relay is as power-on leaves it.
struct Bench : BoardBench {
    Bench() {
        seed();
    }
    bool closed() {
        valves.integrate_to_now();
        return valves.relay_closed();
    }
};
// ... and released.
struct ReleasedBench : Bench {
    ReleasedBench() {
        release_stage();
    }
};

}  // namespace

// ---------------------------------------------------------------------- the relay

TEST(relay_needs_the_release_and_reports_an_unanswered_request) {
    Bench bench;
    CHECK_EQ(bench.stage(), kIdle);
    bench.feed_to(1);
    bench.control(kRelayRequest);
    bench.feed_to(20.3);
    CHECK_EQ(bench.stage(), kIdle);
    CHECK(!bench.closed());
    bench.feed_to(21.5);
    CHECK_EQ(bench.stage(), kIdle | kUnanswered);
    bench.control(0);
    bench.control(kRelayRequest);
    bench.feed_to(25);
    CHECK_EQ(bench.stage(), kIdle | kUnanswered);

    // bit 5 clears it, which the next transfer does not show yet
    bench.control(kRelayRequest | kRearm);
    CHECK_EQ(bench.stage(), kIdle | kUnanswered);
    CHECK_EQ(bench.stage(), kIdle);
    bench.feed_to(44.3);
    CHECK_EQ(bench.stage(), kIdle);
    bench.feed_to(45.5);
    CHECK_EQ(bench.stage(), kIdle | kUnanswered);

    bench.release_stage();
    bench.feed_to(46);
    CHECK(!bench.closed());
    bench.control(kRelayRequest | kRearm);
    bench.feed_to(47);
    CHECK_EQ(bench.stage(), kIdle | kUnanswered);
    CHECK_EQ(bench.stage(), kIdle);
    CHECK(bench.closed());

    bench.power_cycle();
    CHECK_EQ(bench.stage(), kIdle);
    CHECK(!bench.valves.stage_enabled());
}

TEST(released_stage_answers_a_request) {
    ReleasedBench bench;
    bench.control(kRelayRequest);
    bench.feed_to(0.4);
    CHECK(!bench.closed());
    bench.feed_to(1);
    CHECK(bench.closed());
    CHECK_EQ(bench.valves.rail_volts(), kNominalBatteryVolts);
    bench.feed_to(30);
    CHECK_EQ(bench.stage(), kIdle);
    bench.control(0);
    bench.feed_to(31);
    CHECK(!bench.closed());
}

// Register 0x2E0, bit 3.
TEST(relay_filter_delays_the_report) {
    for (const uint32_t filter : {0x0EFu, 0x008u, 0x01Du, 0x0E2u, 0x000u, 0x0E0u}) {
        Bench bench;
        bench.write(asic_reg::kRelayFilter, filter);
        const uint32_t early = (filter & 0x008) != 0 ? kIdle : kIdle | kUnanswered;
        bench.feed_to(1);
        bench.control(kRelayRequest);
        bench.feed_to(1.9);
        CHECK_EQ(bench.stage(), early);
        bench.feed_to(20.3);
        CHECK_EQ(bench.stage(), early);
        bench.feed_to(21.5);
        CHECK_EQ(bench.stage(), kIdle | kUnanswered);
        bench.control(kRelayRequest | kRearm);
        bench.feed_to(22.5);
        CHECK_EQ(bench.stage(), kIdle | kUnanswered);
        CHECK_EQ(bench.stage(), early);
    }
}

TEST(commands_on_a_closed_relay) {
    for (const uint8_t command : std::initializer_list<uint8_t>{0x7, 0xB, 0xF, 0x0, 0x9}) {
        ReleasedBench bench;
        bench.control(kPumpEnableOnly | kRearm | kRelayRequest);
        bench.feed_to(1);
        CHECK(bench.closed());
        bench.valves.relay_command(command);
        bench.feed_to(2);
        CHECK_EQ(bench.closed(), command != 0x0 && command != 0x9);
    }
}

// Shut under a request the relay stays open until bit 5, and during a release it follows the clock.
TEST(release_steps_the_relay_with_the_clock) {
    ReleasedBench bench;
    constexpr uint16_t kRequest = kPumpEnableOnly | kRearm | kRelayRequest;
    const auto clocks = [&bench](int count) {
        for (int i = 0; i < count; i++) {
            bench.valves.relay_port_clock(true, false);
            bench.valves.relay_port_clock(false, false);
        }
    };
    std::vector<uint8_t> commands;
    bench.valves.on_relay_command = [&commands](uint8_t command) { commands.push_back(command); };

    bench.control(kRequest);
    bench.feed_to(1);
    CHECK(bench.closed());
    bench.valves.relay_command(0x9);
    bench.feed_to(2);
    CHECK(!bench.closed());
    bench.feed_to(21.5);
    CHECK_EQ(bench.stage(), kIdle | kBit7 | kUnanswered);

    for (const bool data : {true, false, true, true}) {  // 0xD
        bench.valves.relay_port_clock(true, data);
        bench.valves.relay_port_clock(false, data);
    }
    bench.valves.relay_port_clock(true, false);
    bench.feed_to(23);
    CHECK(!bench.closed());
    bench.control(kRequest);
    bench.feed_to(24);
    CHECK_EQ(bench.stage(), kIdle | kBit7 | kUnanswered);
    CHECK_EQ(bench.stage(), kIdle | kBit7);
    CHECK(bench.closed());
    bench.valves.relay_port_clock(false, false);
    bench.feed_to(25);
    CHECK(!bench.closed());
    clocks(3);
    CHECK(bench.valves.stage_enabled());
    CHECK(!bench.closed());
    bench.control(kRequest);
    bench.feed_to(26);
    CHECK(bench.closed());
    CHECK(commands == (std::vector<uint8_t>{0x9, 0xD, 0x0}) || commands == (std::vector<uint8_t>{0xD, 0x0}));
}

// ---------------------------------------------------------------------- the test supply

TEST(test_supply_reports_its_load) {
    Bench bench;  // works with the stage shut
    bench.control(kTestSupply);
    bench.feed_to(1);
    bench.latch_valves({kInletFl});  // without a setpoint it draws nothing
    bench.feed_to(6);
    CHECK_EQ(bench.stage(), kIdle);
    CHECK(bench.read(asic_reg::kRailAdc) > 1000);

    bench.latch_valves({kOutletFl});
    bench.feed_to(7);
    CHECK_EQ(bench.control(kTestSupply) & kLoaded, kLoaded);  // a write's reply has no filter
    bench.feed_to(25.4);
    CHECK_EQ(bench.stage(), kIdle);
    bench.feed_to(26.5);
    CHECK_EQ(bench.stage(), kIdle | kLoaded);
    bench.latch_valves({});
    bench.feed_to(28);
    CHECK_EQ(bench.stage(), kIdle | kLoaded);
    bench.feed_to(29);
    CHECK_EQ(bench.stage(), kIdle);

    bench.latch_valves({kOutletFl});  // for 10 ms: never
    bench.feed_to(39);
    bench.latch_valves({});
    CHECK_EQ(bench.stage(), kIdle);

    ReleasedBench relay;  // nor with the relay closed
    relay.control(kRelayRequest);
    relay.latch_valves({kOutletFl});
    relay.feed_to(30);
    CHECK_EQ(relay.stage(), kIdle);
}

// The relay and the drivers are off until the monitor runs, and when it stops.
TEST(monitor_enables_the_drivers) {
    constexpr uint32_t kUp = 0x134;  // counts of the rail
    BoardBench bench;
    bench.release_stage();
    bench.wait_ms(1);
    bench.control(kTestSupply | kRelayRequest);
    bench.latch.xfer(0xFFF, 16);
    bench.wait_ms(19);
    CHECK(bench.read(asic_reg::kRailAdc) >= kUp);
    CHECK_EQ(bench.control(kTestSupply | kRelayRequest) & kLoaded, 0u);
    CHECK(!bench.valves.relay_closed());
    CHECK_EQ(bench.valves.coil_amps(kOutletFl), 0.0);

    bench.control(kTestSupply);
    bench.seed();
    bench.wait_ms(2);
    CHECK(bench.read(asic_reg::kRailAdc) <= 38 * 4 + 3);
    CHECK_EQ(bench.control(kTestSupply) & kLoaded, kLoaded);

    bench.latch.xfer(0, 16);
    bench.control(kRelayRequest);
    bench.wait_ms(1);
    CHECK_EQ(bench.read(asic_reg::kRailAdc), 1023u);
    CHECK(bench.valves.relay_closed());
    bench.wait_ms(7);
    CHECK_EQ(bench.read(asic_reg::kRailAdc), 1023u);
    bench.wait_ms(20);
    CHECK(bench.read(asic_reg::kRailAdc) < kUp);
    CHECK(!bench.valves.relay_closed());
}

// ---------------------------------------------------------------------- the pump's bits

TEST(pump_without_current_reports_open_load) {
    Bench bench;
    CHECK_EQ(bench.read(asic_reg::kPumpOpenLoadFilter), 0x007u);
    bench.valves.set_pump_fault(PumpFault::Open);
    bench.control(kPumpDriveOnly);
    bench.feed_to(0.4);
    CHECK_EQ(bench.stage(), kIdle);
    bench.feed_to(0.6);
    CHECK_EQ(bench.stage(), kIdle | kOpenLoad);
    CHECK_EQ(bench.control(0), kIdle | kOpenLoad);
    CHECK_EQ(bench.stage(), kIdle | kOpenLoad);
    bench.feed_to(1.2);
    CHECK_EQ(bench.stage(), kIdle);

    bench.write(asic_reg::kPumpOpenLoadFilter, 0x010);
    bench.control(kPumpDriveOnly);
    bench.feed_to(20.6);
    CHECK_EQ(bench.stage(), kIdle);
    bench.feed_to(20.8);
    CHECK_EQ(bench.stage(), kIdle | kOpenLoad);
}

TEST(pump_current_clears_bit_6) {
    Bench bench;
    CHECK_EQ(bench.control(kPumpEnableOnly), kIdle);  // the reply: before the write
    CHECK_EQ(bench.stage(), kIdle | kBit7);
    bench.feed_to(1);
    CHECK_EQ(bench.control(kPumpOn), kIdle | kBit7);
    bench.feed_to(1.092);
    CHECK_EQ(bench.stage(), kIdle | kBit7);
    bench.feed_to(1.096);
    CHECK_EQ(bench.stage(), kBit7);
    bench.feed_to(4);
    CHECK_EQ(bench.control(kPumpEnableOnly), kBit7);
    bench.feed_to(4.018);
    CHECK_EQ(bench.stage(), kBit7);
    bench.feed_to(4.022);
    CHECK_EQ(bench.stage(), kIdle | kBit7);
}

// An output without a load.
TEST(output_bit_4_reports_itself) {
    Bench bench;
    bench.control(asic_reg::kOutputBit4);
    bench.feed_to(0.4);
    CHECK_EQ(bench.stage(), kIdle);
    bench.feed_to(1);
    CHECK_EQ(bench.stage(), kIdle | asic_reg::kStageOutputBit4OpenLoad);
    bench.control(0);
    CHECK_EQ(bench.stage(), kIdle);
}

// ---------------------------------------------------------------------- the latch

TEST(latch_reads_back_the_outputs) {
    ValveLatch latch;
    CHECK_EQ(latch.xfer(latch_bit(kFrontUsv), 16), 0x3FFFu);
    CHECK_EQ(latch.xfer(latch_bit(kOutletFl), 16), 0x1FFDu);
    CHECK_EQ(latch.xfer(0, 16), 0x1BFFu);
    CHECK_EQ(latch.xfer(0, 16), 0x1FFFu);

    Valves::OutputFeedback outputs{.rail_up = true, .conducting = 0};
    ValveLatch fed;
    fed.feedback = [&outputs] { return outputs; };
    CHECK_EQ(fed.xfer(latch_bit(kInletFl), 16), 0x3FFFu);
    CHECK_EQ(fed.xfer(0, 16), 0x1FFFu);
    CHECK_EQ(fed.xfer(latch_bit(kOutletFl), 16), 0x1FFFu);
    outputs = {.rail_up = false, .conducting = latch_bit(kOutletFl)};
    CHECK_EQ(fed.xfer(0, 16), 0x3000u);
    outputs = {.rail_up = true, .conducting = 0};
    CHECK_EQ(fed.xfer(0, 16), 0x3FFFu);  // the rail was down
    CHECK_EQ(fed.xfer(0, 16), 0x1FFFu);  // a frame was taken with it up
    fed.power_reset();
    CHECK_EQ(fed.xfer(0, 16), 0x3FFFu);
}

TEST(latch_sees_the_outputs_that_conduct) {
    AsicBench bench;
    bench.latch.feedback = [&bench] { return bench.valves.output_feedback(); };
    bench.close_relay();
    bench.setpoint(kInletFl, 0x7F);
    for (const int valve : {kInletFl, kOutletFl, kFrontHsv, kRearHsv}) {
        bench.latch_valves({valve, kInletFr});  // the other one has no setpoint
        bench.wait_ms(5);
        CHECK_EQ(bench.latch.xfer(0, 16), 0x1FFFu & ~uint32_t(latch_bit(valve)));
        bench.wait_ms(20);
    }
    bench.control(0);
    bench.wait_ms(100);
    CHECK_EQ(bench.latch.xfer(0, 16), 0x3000u);
}

TEST(latch_remembers_when_a_bit_was_set) {
    AsicBench bench;
    CHECK_EQ(bench.valves.last_latched(0), kNever);
    bench.at_ms(3);
    bench.latch_valves({kFrontHsv});  // bit 0
    bench.at_ms(4);
    bench.latch_valves({kFrontHsv});
    CHECK_EQ(bench.valves.latched_since(0), bench.ticks(3));
    CHECK(bench.valves.latched_lately(0, 0.001));
    bench.latch_valves({});
    bench.at_ms(6);
    CHECK(!bench.valves.latched_lately(0, 0.001));
    CHECK(bench.valves.latched_lately(0, 0.003));
}

// ---------------------------------------------------------------------- what goes with a loss of the supply

TEST(power_loss_forgets_what_was_written) {
    AsicBench bench;
    bench.close_relay();
    bench.configure_regulators();
    bench.setpoint(kInletFl, 0x7F);
    bench.latch_valves({kInletFl});
    bench.wait_ms(20);
    bench.valves.integrate_to_now();
    CHECK(bench.valves.coil_amps(kInletFl) > 0.9);
    bench.valves.relay_port_clock(true, true);  // one bit of a command
    bench.asic.power_reset();
    CHECK(!bench.valves.stage_enabled());
    CHECK_EQ(bench.valves.regulators_configured(), 0u);
    bench.wait_ms(20);
    bench.valves.integrate_to_now();
    CHECK(!bench.valves.relay_closed());
    CHECK_EQ(bench.valves.coil_amps(kInletFl), 0.0);
    int commands = 0;
    bench.valves.on_relay_command = [&commands](uint8_t) { commands++; };
    for (int i = 0; i < 3; i++) {
        bench.valves.relay_port_clock(false, false);
        bench.valves.relay_port_clock(true, false);
    }
    CHECK_EQ(commands, 0);
    bench.valves.relay_port_clock(false, false);
    bench.valves.relay_port_clock(true, false);
    CHECK_EQ(commands, 1);
}

TEST(valves_snapshot) {
    const auto set_up = [](AsicBench& bench) {
        bench.close_relay();
        bench.configure_regulators();
        bench.setpoint(kFrontUsv, 0x7F);
        bench.latch_valves({kFrontUsv, kOutletFl});
        bench.control(kPumpOn | kRelayRequest);
        bench.valves.start_thermal(40);
        bench.wait_ms(1.3);
        bench.valves.thermal_step(0.0013);
        bench.valves.relay_port_clock(true, true);
    };
    AsicBench original;
    set_up(original);
    AsicBench restored;
    restored.now = original.now;
    reload(original.asic, restored.asic);
    reload(original.valves, restored.valves);
    reload(original.latch, restored.latch);
    for (AsicBench* bench : {&original, &restored}) {
        bench->wait_ms(1);
        bench->valves.advance_pump();
        bench->valves.thermal_step(0.001);
        bench->valves.integrate_to_now();
    }
    CHECK(original.valves.coils().currents() == restored.valves.coils().currents());
    CHECK(original.valves.coil_amps(kOutletFl) > 0);
    CHECK_EQ(original.valves.pump_speed(), restored.valves.pump_speed());
    CHECK_EQ(original.valves.pump_stage_temp_c(), restored.valves.pump_stage_temp_c());
    CHECK_EQ(original.valves.coil_temp_c(kOutletFl), restored.valves.coil_temp_c(kOutletFl));
    CHECK_EQ(original.stage(), restored.stage());
    CHECK_EQ(original.latch.xfer(0, 16), restored.latch.xfer(0, 16));
}

// ---------------------------------------------------------------------- time, and who watches

// The means over a stimulus's steps are those of the steps, wherever the machine stopped after them.
TEST(input_steps_have_their_own_time) {
    const auto run = [](double late_ms) {
        AsicBench bench;
        bench.valves.start_thermal(25);
        bench.control(kPumpOn);
        std::vector<double> temperatures;
        for (int ms = 1; ms <= 400; ms++) {
            bench.at_ms(ms + late_ms * (ms % 3));
            bench.valves.begin_input_step(bench.ticks(ms));
            bench.valves.advance_pump();
            bench.valves.thermal_step(0.001);
            bench.valves.end_input_step();
            temperatures.push_back(bench.valves.pump_stage_temp_c());
        }
        return temperatures;
    };
    const std::vector<double> exact = run(0);
    CHECK(exact.back() > 25.1);
    CHECK(exact == run(0.01));
}

// What changes acts from its own time on, whether or not somebody looked just before.
TEST(changes_do_not_reach_back) {
    struct Driven : BoardBench {
        common::Net<double> battery{kNominalBatteryVolts};
        bool looks = false;

        void then(double ms) {
            wait_ms(ms);
            if (looks) {
                valves.integrate_to_now();
                valves.advance_pump();
            }
        }
    };
    const auto run = [](Driven& bench, bool looks) {
        bench.looks = looks;
        Valves& valves = bench.valves;
        valves.connect_rail(bench.battery);
        bench.release_stage();
        bench.seed();
        std::vector<double> states;
        const auto record = [&] {
            for (const double amps : valves.coils().currents()) {
                states.push_back(amps);
            }
            states.push_back(valves.rail_volts());
            states.push_back(double(valves.rail_adc()));
            states.push_back(valves.advance_pump());
            states.push_back(valves.pump_terminal_filtered_volts());
        };
        const auto step = [&](auto change) {
            change();
            record();
            bench.then(0.7);
        };
        step([&] { bench.control(kPumpOn | kRelayRequest); });
        step([&] { valves.set_setpoint(kInletFl, 0x80); });
        step([&] { bench.latch.pattern.set(0xFFF, bench.now); });
        step([&] { valves.set_setpoint(kFrontUsv, 0x80); });
        step([&] { valves.set_regulators_configured(Valves::kRegulatedValves); });
        step([&] { valves.set_suction_level(kFrontHsv, 0.4); });
        step([&] { bench.battery.set(12, bench.now); });
        step([&] { valves.set_coil_series_ohms(kOutletFl, 5); });
        step([&] { valves.set_coil_fault(kOutletRr, CoilFault::Open); });
        step([&] { valves.set_pump_fault(PumpFault::Open); });
        step([&] { valves.set_pump_fault(PumpFault::Ok); });
        step([&] {
            bench.feed(0);
            valves.integrate_to_now();  // it changes no output
        });
        step([&] { valves.set_relay_fault(RelayFault::StuckOpen); });
        step([&] { valves.set_relay_fault(RelayFault::None); });
        step([&] { bench.error_pulse(); });  // the monitor switches everything off
        step([&] { bench.seed(); });
        step([&] { valves.relay_command(0x9); });
        step([&] { bench.control(kTestSupply); });
        step([&] { valves.power_lost(); });
        step([&] { valves.power_on(bench.now); });
        valves.integrate_to_now();
        record();
        return states;
    };
    Driven watched;
    Driven alone;
    const std::vector<double> expected = run(watched, true);
    const std::vector<double> states = run(alone, false);
    CHECK_EQ(states.size(), expected.size());
    CHECK(expected[16 * 5 + kInletFl] > 0.3);
    double largest = 0;
    for (size_t i = 0; i < states.size(); i++) {
        largest = std::max(largest, std::abs(states[i] - expected[i]));
    }
    CHECK(largest < 1e-9);
}

TEST(battery_drives_everything) {
    AsicBench bench;
    common::Net<double> battery{kNominalBatteryVolts};
    bench.valves.connect_rail(battery);
    bench.close_relay();
    bench.latch_valves({kOutletFl});
    bench.control(kPumpOn | kRelayRequest);
    battery.set(9, bench.now);
    bench.wait_ms(300);
    bench.valves.integrate_to_now();
    CHECK_EQ(bench.valves.rail_volts(), 9.0);
    CHECK(std::abs(bench.valves.coil_amps(kOutletFl) - 9 / kOutletCoil.ohms) < 1e-6);
    CHECK(bench.read(asic_reg::kPumpMotorAdc) <= 9 * 66.5 + 1);
}

// The temperatures start with the currents of their first step, not with what was there before.
TEST(thermal_starts_from_now) {
    AsicBench bench;
    bench.close_relay();
    bench.latch_valves({kOutletFl});
    bench.control(kPumpOn | kRelayRequest);
    bench.wait_ms(100);
    bench.latch_valves({});
    bench.control(kRelayRequest);
    bench.wait_ms(100);
    bench.valves.start_thermal(25);
    bench.wait_ms(10);
    bench.valves.thermal_step(0.01);
    CHECK_EQ(bench.valves.coil_temp_c(kOutletFl), 25.0);
    CHECK_EQ(bench.valves.pump_stage_temp_c(), 25.0);
    CHECK_EQ(bench.valves.thermal().coil_peak_c, 25.0);
}

TEST(observer_sees_every_command) {
    AsicBench bench;
    std::vector<ValveCommand> seen;
    bench.valves.observe_commands([&seen](const ValveCommand& command) { seen.push_back(command); });
    bench.at_ms(2);
    bench.setpoint(kRearUsv, 51);
    bench.at_ms(3);
    bench.latch_valves({kRearUsv});
    bench.latch_valves({});
    CHECK_EQ(seen.size(), 3u);
    CHECK_EQ(seen[0].kind, ValveCommand::Kind::Setpoint);
    CHECK_EQ(seen[0].valve, kRearUsv);
    CHECK(std::abs(seen[0].amps - 0.4) < 1e-12);
    CHECK(std::abs(seen[0].t - 0.002) < 1e-9);
    CHECK_EQ(seen[1].kind, ValveCommand::Kind::Latch);
    CHECK_EQ(seen[1].pattern, latch_bit(kRearUsv));
    CHECK_EQ(seen[2].pattern, 0u);
}

// ---------------------------------------------------------------------- the fault points

TEST(fault_points_of_the_loads) {
    common::FaultList faults;
    AsicBench bench({.list = &faults, .prefix = "board"});
    const auto named = [](const char* path, const char* effect, double from) {
        common::FaultRecord record = fault(path, common::EffectKind::Named, from, from + 1);
        record.effect.name = effect;
        return record;
    };
    common::FaultRecord resistance = named("board.valves.coil[8]", "resistance", 2);
    resistance.effect.value = 4;
    faults.attach(fault("board.valves.coil[4]", common::EffectKind::Open, 1, 2));
    faults.attach(named("board.valves.coil[0]", "short", 1));
    faults.attach(resistance);
    faults.attach(fault("board.valves.relay", common::EffectKind::Open, 3, 4));
    faults.attach(named("board.valves.pump", "run_on", 1));
    faults.attach(named("board.valves.pump", "stall", 2));
    faults.attach(named("board.valves.pump", "short", 3));
    faults.attach(named("board.valves.pump", "disconnected", 4));
    faults.commit();
    for (const char* path : {"board.valves.coil[4]", "board.valves.relay", "board.valves.pump"}) {
        bool refused = false;
        try {
            faults.attach(named(path, "melted", 1));
        } catch (const std::runtime_error&) {
            refused = true;
        }
        CHECK(refused);
    }

    const auto tick = [&](double seconds) { faults.tick(seconds, common::FaultPhase::Inputs); };
    bench.close_relay();
    tick(0);
    CHECK_EQ(bench.valves.pump_fault(), PumpFault::Ok);
    tick(1);
    CHECK_EQ(bench.valves.coils().fault(kOutletFl), CoilFault::Open);
    CHECK_EQ(bench.valves.coils().fault(kInletFl), CoilFault::Short);
    CHECK(bench.valves.pump_driven());
    tick(2);
    CHECK_EQ(bench.valves.coils().fault(kOutletFl), CoilFault::None);
    CHECK_EQ(bench.valves.coils().fault(kInletFl), CoilFault::None);
    CHECK_EQ(bench.valves.coils().series_ohms(kFrontUsv), 4.0);
    CHECK_EQ(bench.valves.pump_fault(), PumpFault::Stall);
    tick(3);
    CHECK_EQ(bench.valves.coils().series_ohms(kFrontUsv), 0.0);
    CHECK_EQ(bench.valves.relay_fault(), RelayFault::StuckOpen);
    CHECK(!bench.valves.relay_closed());
    CHECK_EQ(bench.valves.pump_fault(), PumpFault::Short);
    tick(4);
    CHECK(bench.valves.relay_closed());
    CHECK_EQ(bench.valves.pump_fault(), PumpFault::Open);
}

TEST(fault_point_of_the_read_back) {
    common::FaultList faults;
    ValveLatch latch({.list = &faults, .prefix = "board.latch"});
    common::FaultRecord stuck = fault("board.latch.readback", common::EffectKind::Stuck, 1, 3);
    stuck.effect.mask = 0x008;
    common::FaultRecord flipped = fault("board.latch.readback", common::EffectKind::Flip, 2, 3);
    flipped.effect.mask = 0x100;
    common::FaultRecord held_high = fault("board.latch.readback", common::EffectKind::Stuck, 1, 3);
    held_high.effect.mask = 0x040;
    held_high.effect.bits = 0x040;
    faults.attach(stuck);
    faults.attach(held_high);
    faults.attach(flipped);
    faults.commit();
    latch.xfer(0x0F0, 16);
    uint32_t expected[] = {0x1F0F, 0x1F47, 0x1E47, 0x1F0F};
    for (int second = 0; second < 4; second++) {
        faults.tick(second, common::FaultPhase::Inputs);
        CHECK_EQ(latch.xfer(0x0F0, 16), expected[second]);
        CHECK_EQ(latch.last(), 0x0F0);
    }
}

TEST(effects_that_a_point_does_not_have) {
    const common::FaultContext context{};
    common::Effect stuck;
    stuck.kind = common::EffectKind::Stuck;
    CoilState coil;
    CHECK(!apply_effect(coil, stuck, context));
    PumpFault pump = PumpFault::Ok;
    CHECK(!apply_effect(pump, stuck, context));
    RelayFault contact = RelayFault::None;
    CHECK(apply_effect(contact, stuck, context));
    CHECK_EQ(contact, RelayFault::StuckClosed);
    common::Effect flip;
    flip.kind = common::EffectKind::Flip;
    CHECK(!apply_effect(contact, flip, context));
}
