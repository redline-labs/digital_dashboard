// The ASIC by its frames: the register file, the supply's status, the levels of its channels, the sensors, the faults.
// The readings are a unit's (November 2026).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <utility>
#include <vector>

#include "mctest/test.h"
#include "valve_bench.h"

using namespace sim;
using namespace sim::mk60e5;
using namespace sim::mk60e5::test;

namespace {

constexpr uint32_t kSupplyStatus = asic_reg::kSupplyStatus;

}  // namespace

// ---------------------------------------------------------------------- the frames and the register file

TEST(replies_belong_to_the_frame_before) {
    AsicBench bench;
    CHECK(bench.select({0x268, 0x0B0, 0x26C, 0x155, 0x268, 0, 0}) ==
          (std::vector<uint32_t>{0x300, 0x0FF, 877, 0x0FF, 0, 0x155, 0}));
    CHECK_EQ(bench.read(0), 0u);
    CHECK_EQ(bench.asic.writes(), 1u);
}

TEST(registers_at_power_up) {
    AsicBench bench;
    constexpr std::pair<uint32_t, uint32_t> kPowerUp[] = {
        {0x000, 0x000}, {0x008, 0x0AE}, {0x010, 0x000}, {0x048, 0x3FF}, {0x100, 0x008}, {0x108, 0x0FF}, {0x110, 10},
        {0x138, 10},    {0x150, 0x01B}, {0x158, 0x01B}, {0x160, 0x01B}, {0x168, 0x01B}, {0x170, 0x200}, {0x178, 0x000},
        {0x180, 0x180}, {0x188, 0x280}, {0x190, 0x000}, {0x198, 0x1DC}, {0x1A0, 0x2B0}, {0x1A8, 0x00F}, {0x1B0, 0x180},
        {0x1B8, 0x280}, {0x1C0, 0x000}, {0x1C8, 0x180}, {0x1D0, 0x280}, {0x1D8, 0x000}, {0x1E0, 0x3D4}, {0x1E8, 0x01B},
        {0x1F0, 0x180}, {0x1F8, 0x280}, {0x218, 0x000}, {0x220, 0x000}, {0x238, 0x008}, {0x258, 0x020}, {0x260, 0x088},
        {0x268, 0x0FF}, {0x270, 0x000}, {0x280, 0x3F0}, {0x288, 0x300}, {0x298, 0x00F}, {0x2C8, 0x001}, {0x2E0, 0x0EF},
        {0x2E8, 0x007}, {0x2F8, 0x000}, {0x318, 0x000},
    };
    for (const auto& [address, value] : kPowerUp) {
        CHECK_EQ(bench.read(address), value);
    }
}

TEST(registers_keep_the_bits_they_have) {
    AsicBench bench;
    struct Mask {
        uint32_t address;
        uint32_t after_ones;
        uint32_t after_zeros;
    };
    constexpr Mask kMasks[] = {
        {0x268, 0x3FF, 0}, {0x270, 0x1FF, 0}, {0x238, 0x00F, 0x008}, {0x280, 0x3FF, 0}, {0x288, 0x3FF, 0},
        {0x2E0, 0x3FF, 0}, {0x150, 0x03F, 0}, {0x158, 0x0FF, 0},     {0x160, 0x03F, 0}, {0x168, 0x03F, 0},
        {0x170, 0x3FF, 0}, {0x178, 0x3FF, 0}, {0x218, 0x1FF, 0},     {0x108, 0x0FF, 0}, {0x2F8, 0x3FF, 0},
        {0x190, 0x3FF, 0}, {0x1D8, 0x3FF, 0}, {0x220, 0, 0},         {0x110, 10, 10},   {0x138, 10, 10},
    };
    for (const Mask& mask : kMasks) {
        bench.write(mask.address, 0x3FF);
        CHECK_EQ(bench.read(mask.address), mask.after_ones);
        bench.write(mask.address, 0);
        CHECK_EQ(bench.read(mask.address), mask.after_zeros);
    }
    bench.write(0x238, 0x006);
    CHECK_EQ(bench.read(0x238), 0x006u);
    bench.write(0x2C8, 0x010);
    CHECK_EQ(bench.read(0x2C8), 0x011u);
    bench.write(0x008, 0x002);  // no reset
    CHECK_EQ(bench.read(0x008), 0x0AEu);
    CHECK_EQ(bench.read(0x2C8), 0x011u);
}

TEST(hold_register_reads_no_echo) {
    AsicBench bench;
    CHECK_EQ(bench.read(asic_reg::kHold), 0x088u);
    constexpr std::pair<uint32_t, uint32_t> kSteps[] = {
        {0x010, 0x028}, {0x000, 0x008}, {0x008, 0x098}, {0x000, 0x088}, {0x020, 0x0C8}, {0x000, 0x088},
        {0x030, 0x068}, {0x000, 0x008}, {0x3C0, 0x008}, {0x002, 0x002}, {0x000, 0x000}, {0x001, 0x009},
        {0x004, 0x00C}, {0x018, 0x038}, {0x003, 0x003}, {0x019, 0x039}, {0x008, 0x098},
    };
    for (const auto& [written, reads] : kSteps) {
        bench.write(asic_reg::kHold, written);
        CHECK_EQ(bench.read(asic_reg::kHold), reads);
    }
}

TEST(soft_reset) {
    BoardBench bench;
    bench.select({0x26C, 0x1AA, 0x2E4, 0x0E2, 0x104, 0x00F, 0x244, 0x14A, 0x23C, 0x006, 0x24C, 0x090, 0x2CC, 0x010});
    CHECK(bench.asic.can_transceivers().level());
    CHECK(bench.asic.configuration().adc_period);
    CHECK_EQ(bench.read(kSupplyStatus), 0x278u);
    CHECK_EQ(bench.read(0x268), 0x1AAu);

    // the data frame still answers; after it the select is silent
    const std::vector<uint32_t> replies = bench.select({0x00C, 0x001, 0x268, 0x2E0, 0x100, 0x008, 0x000});
    CHECK_EQ(replies[1], 0x0AEu);
    for (size_t i = 2; i < replies.size(); i++) {
        CHECK_EQ(replies[i], 0u);
    }

    CHECK(!bench.asic.can_transceivers().level());
    CHECK(!bench.asic.configuration().adc_period);
    CHECK(!bench.asic.configuration().monitor_reset_delay);
    CHECK_EQ(bench.monitor.state(), SafetyMonitor::State::Reset);
    CHECK_EQ(bench.status(), 0x360u);
    constexpr std::pair<uint32_t, uint32_t> kAfter[] = {{0x268, 0x0FF}, {0x2E0, 0x0EF}, {0x100, 0x008},
                                                        {0x2C8, 0x001}, {0x240, 0},     {0x238, 0},
                                                        {0x248, 0},     {0x2D0, 0},     {0x008, 0x0AE}};
    for (const auto& [address, value] : kAfter) {
        CHECK_EQ(bench.read(address), value);
    }
    bench.write(asic_reg::kCanEnable, 0x090);
    CHECK(bench.asic.can_transceivers().level());
}

TEST(soft_reset_forgets_a_supply_dip) {
    AsicBench bench;
    bench.read(kSupplyStatus);
    bench.asic.on_battery(5);
    bench.asic.on_battery(13.5);
    bench.select({0x00C, 0x001});
    CHECK_EQ(bench.read(kSupplyStatus), 0u);
}

TEST(soft_reset_lets_the_loads_go) {
    AsicBench bench;
    bench.close_relay();
    bench.configure_regulators();
    bench.write(asic_reg::kAdcPeriod, asic_reg::kAdcPeriodConfigured);
    bench.write(asic_reg::kSuctionLevelFront, 0x035);
    bench.write(asic_reg::kSuctionLevelRear, 0x035);
    bench.write(asic_reg::kRelayFilter, 0);
    bench.write(asic_reg::kPumpOpenLoadFilter, 0x010);
    bench.control(kPumpOn | kRelayRequest | asic_reg::kOutputBit4);
    bench.wait_ms(200);
    CHECK_EQ(bench.stage(), 0x090u);
    bench.select({0x00C, 0x001});
    CHECK(!bench.valves.pump_driven());
    CHECK_EQ(bench.valves.regulators_configured(), 0u);
    CHECK_EQ(bench.valves.supply().adc_conversion_seconds, kRailAdcConversionSeconds);
    bench.wait_ms(1);
    CHECK_EQ(bench.stage(), 0x040u);
    CHECK(!bench.valves.relay_closed());
    CHECK(bench.valves.stage_enabled());  // the relay's driver is another chip

    // the suction valves have no level, and the filters are those of the power-up
    bench.latch_valves({kFrontHsv, kRearHsv});
    bench.control(kRelayRequest);
    bench.wait_ms(100);
    bench.valves.integrate_to_now();
    CHECK(bench.valves.coil_amps(kFrontHsv) > 2);
    CHECK(bench.valves.coil_amps(kRearHsv) > 2);
    bench.valves.relay_command(0x9);
    bench.valves.set_pump_fault(PumpFault::Open);
    bench.control(kPumpOn | kRelayRequest);
    bench.wait_ms(2);
    CHECK_EQ(bench.stage(), 0x0C4u);
}

TEST(power_loss) {
    BoardBench bench;
    bench.wait_ms(1);
    bench.write(0x268, 0x155);
    bench.write(asic_reg::kCanEnable, 0x090);
    bench.control(asic_reg::kOutputBit4);
    bench.asic.on_battery(18);
    bench.asic.on_battery(13.5);
    bench.send(SafetyMonitor::kSeedA);  // the monitor has reported the over-voltage
    bench.asic.begin();
    bench.asic.xfer(0x268, 10);
    bench.asic.power_reset();
    bench.monitor.power_reset();
    CHECK_EQ(bench.asic.xfer(0x268, 10), 0x3E0u);  // the first frame of a select
    bench.wait_ms(5);
    CHECK_EQ(bench.read(0x268), 0x0FFu);
    CHECK_EQ(bench.stage(), 0x040u);
    CHECK(!bench.asic.can_transceivers().level());
    bench.asic.on_battery(18);
    CHECK_EQ(bench.read(kSupplyStatus) & 0x080, 0x080u);
    CHECK_EQ(bench.read(kSupplyStatus) & 0x080, 0x080u);

    // back while the supply is still over: held from the start
    bench.asic.power_reset();
    CHECK(bench.monitor.held_in_reset());
    bench.asic.on_battery(13.5);
    CHECK(!bench.monitor.held_in_reset());
}

TEST(output_bit_4_starts_anew_after_a_power_loss) {
    AsicBench bench;
    bench.control(asic_reg::kOutputBit4);
    bench.wait_ms(5);
    CHECK_EQ(bench.stage() & asic_reg::kStageOutputBit4OpenLoad, asic_reg::kStageOutputBit4OpenLoad);
    bench.asic.power_reset();
    bench.control(asic_reg::kOutputBit4);
    CHECK_EQ(bench.stage() & asic_reg::kStageOutputBit4OpenLoad, 0u);
}

TEST(writes_are_told) {
    AsicBench bench;
    std::vector<std::pair<uint32_t, uint16_t>> seen;
    bench.asic.on_write = [&seen](uint32_t index, uint16_t value) { seen.emplace_back(index, value); };
    const uint64_t reads = bench.asic.reads();
    bench.select({0x264, 0x020, 0x0B0, 0x2F4, 0x3FF});
    CHECK(seen == (std::vector<std::pair<uint32_t, uint16_t>>{{0x260 >> 3, 0x020}, {0x2F0 >> 3, 0x3FF}}));
    CHECK_EQ(bench.asic.reads(), reads + 1);
    CHECK_EQ(bench.asic.writes(), 2u);
}

TEST(can_registers) {
    AsicBench bench;
    std::vector<bool> seen;
    bench.asic.can_transceivers().listen([&seen](bool on, uint64_t) { seen.push_back(on); });
    const auto on = [&bench] { return bench.asic.can_transceivers().level(); };
    CHECK(!on());
    CHECK_EQ(bench.read(0x248), 0x080u);

    for (const uint32_t word : {0x24Cu, 0x24Eu}) {
        for (const uint32_t data : {0x090u, 0x190u}) {
            bench.select({word, 0});
            bench.select({word, data});
            CHECK(on());
            CHECK_EQ(bench.read(0x248), 0x0C0u);
        }
        for (const uint32_t data : {0x000u, 0x080u, 0x010u, 0x100u, 0x110u, 0x180u}) {
            bench.select({word, 0x090});
            bench.select({word, data});
            CHECK(!on());
            CHECK_EQ(bench.read(0x248), 0x080u);
        }
    }
    CHECK(!seen.empty());

    constexpr std::pair<uint32_t, uint32_t> kMode[] = {{0x14A, 0x14A}, {0x16B, 0x14A}, {0x14B, 0x14A},
                                                       {0x16A, 0x14A}, {0x3FF, 0x3DE}, {0x000, 0x000}};
    for (const auto& [written, kept] : kMode) {
        bench.write(asic_reg::kCanMode, written);
        CHECK_EQ(bench.read(asic_reg::kCanMode), kept);
    }
    bench.write(asic_reg::kCanEnable, 0x090);
    bench.asic.power_reset();
    CHECK(!on());
    CHECK_EQ(bench.read(0x248), 0x080u);
}

// ---------------------------------------------------------------------- the configuration of the regulators

TEST(regulators_need_their_words) {
    AsicBench bench;
    bench.close_relay();
    constexpr uint16_t kUsvs = 0x300;
    constexpr uint16_t kWithoutUsvs = Valves::kRegulatedValves & ~kUsvs;
    CHECK_EQ(bench.valves.regulators_configured(), 0u);
    bench.configure_regulators();
    CHECK_EQ(bench.valves.regulators_configured(), Valves::kRegulatedValves);

    bench.asic.power_reset();
    CHECK_EQ(bench.valves.regulators_configured(), 0u);
    for (size_t i = 1; i < asic_reg::kRegulatorConfiguration.size(); i++) {
        bench.write(asic_reg::kRegulatorConfiguration[i].address, asic_reg::kRegulatorConfiguration[i].value);
    }
    bench.write(asic_reg::kRegulatorConfiguration[0].address, 0x0D4);
    CHECK_EQ(bench.valves.regulators_configured(), kWithoutUsvs);
    CHECK_EQ(bench.asic.configuration().regulators, kWithoutUsvs);

    // the front USV holds less than its setpoint, and lets go
    bench.release_stage();
    bench.control(kRelayRequest);
    bench.wait_ms(5);
    bench.setpoint(kFrontUsv, 0x7F);
    bench.latch_valves({kFrontUsv});
    const auto reading = [&bench] { return int(bench.read(kValveWiring[kFrontUsv].setpoint_register) >> 2); };
    bench.wait_ms(8);
    CHECK(std::abs(reading() - 113) <= 3);
    bench.wait_ms(92);
    CHECK(reading() <= 21);
    bench.latch_valves({});
    bench.configure_regulators();
    bench.wait_ms(10);
    bench.latch_valves({kFrontUsv});
    bench.wait_ms(90);
    CHECK_EQ(reading(), 0x7F);
}

TEST(regulator_words_written_again) {
    AsicBench bench;
    bench.close_relay();
    bench.configure_regulators();
    const auto& [usv_enable, usv_tuning, front_inlets, rear_inlets] = asic_reg::kRegulatorConfiguration;
    for (const asic_reg::ConfigWord& inlets : {front_inlets, rear_inlets}) {
        for (const uint32_t other : {0x000u, 0x3FFu}) {
            bench.write(inlets.address, other);
            CHECK_EQ(bench.valves.regulators_configured(), uint16_t(Valves::kRegulatedValves & ~inlets.valves));
            bench.write(inlets.address, inlets.value);
            CHECK_EQ(bench.valves.regulators_configured(), Valves::kRegulatedValves);
        }
    }
    bench.write(usv_enable.address, 0);
    CHECK_EQ(bench.valves.regulators_configured(), Valves::kRegulatedValves);
    CHECK_EQ(bench.asic.configuration().detuned, 0u);

    // the read-back of the front USV at 1000 mA, over 100 ms
    const auto swing = [&bench] {
        bench.setpoint(kFrontUsv, 0x7F);
        bench.latch_valves({kFrontUsv});
        bench.wait_ms(30);
        uint32_t lowest = 0x3FF;
        uint32_t highest = 0;
        for (int ms = 0; ms < 100; ms++) {
            bench.wait_ms(1);
            const uint32_t reading = bench.read(kValveWiring[kFrontUsv].setpoint_register) >> 2;
            lowest = std::min(lowest, reading);
            highest = std::max(highest, reading);
        }
        bench.latch_valves({});
        bench.wait_ms(10);
        return std::pair{lowest, highest};
    };
    const auto is_tuned = [&swing] {
        const auto [lowest, highest] = swing();
        return lowest >= 126 && highest <= 128;
    };
    CHECK(is_tuned());
    bench.write(usv_tuning.address, 0);
    CHECK_EQ(bench.valves.regulators_configured(), Valves::kRegulatedValves);
    CHECK_EQ(bench.asic.configuration().detuned, usv_tuning.valves);
    const auto [lowest, highest] = swing();
    CHECK(lowest >= 116 && lowest <= 120);
    CHECK(highest >= 134 && highest <= 138);
    bench.write(usv_tuning.address, usv_tuning.value);
    CHECK_EQ(bench.asic.configuration().detuned, 0u);
    CHECK(is_tuned());
}

TEST(detuned_read_back_swings_with_its_period) {
    AsicBench bench;
    bench.close_relay();
    bench.configure_regulators();
    bench.write(0x188, 0);
    bench.setpoint(kFrontUsv, 0x7F);
    bench.latch_valves({kFrontUsv});
    bench.at_ms(10 * 10.3 + 10.3 / 4);  // a quarter of a period past a zero
    const auto reading = [&bench] { return int(bench.read(0x118)); };
    const int high = reading();
    bench.wait_ms(10.3 / 2);
    const int low = reading();
    bench.wait_ms(10.3 / 2);
    CHECK(std::abs(high - (508 + 38)) <= 2);
    CHECK(std::abs(low - (508 - 38)) <= 2);
    CHECK(std::abs(reading() - high) <= 1);
}

TEST(current_read_back) {
    AsicBench bench;
    bench.close_relay();
    bench.configure_regulators();
    const auto reading = [&bench] { return bench.read(0x118); };
    CHECK_EQ(bench.read(asic_reg::kRailAdc), 1023u);
    CHECK_EQ(reading(), 10u);
    bench.setpoint(kFrontUsv, 0xE5);
    bench.latch_valves({kFrontUsv});
    bench.wait_ms(1);
    CHECK(reading() > 72 * 4 && reading() < 88 * 4);
    bench.wait_ms(40);
    CHECK_EQ(reading(), 0xE5u * 4);
    bench.setpoint(kFrontUsv, 0xBF);
    bench.wait_ms(20);
    CHECK_EQ(reading(), 0xBFu * 4);
    bench.latch_valves({});
    bench.wait_ms(1);
    CHECK_EQ(reading(), 10u);
}

TEST(inlet_reads_back_in_its_own_register) {
    AsicBench bench;
    bench.close_relay();
    bench.configure_regulators();
    bench.setpoint(kInletFl, 0x7F);
    bench.latch_valves({kInletFl});
    bench.wait_ms(40);
    CHECK_EQ(bench.read(0x128), 0x7Fu * 4);
    CHECK_EQ(bench.read(0x120), 10u);
}

TEST(suction_levels_reach_their_valves) {
    AsicBench bench;
    bench.close_relay();
    bench.write(asic_reg::kSuctionLevelFront, 0x0E9);
    bench.write(asic_reg::kSuctionLevelRear, 0x035);
    bench.latch_valves({kFrontHsv, kRearHsv});
    bench.wait_ms(50);
    bench.valves.integrate_to_now();
    CHECK(std::abs(bench.valves.coil_amps(kFrontHsv) - 1.846) < 0.001);
    CHECK(std::abs(bench.valves.coil_amps(kRearHsv) - 0.420) < 0.001);
}

TEST(adc_period_follows_its_register) {
    AsicBench bench;
    const auto period = [&bench] { return bench.valves.supply().adc_conversion_seconds; };
    CHECK_EQ(period(), kRailAdcConversionSeconds);
    bench.write(0x008, 0x002);
    bench.write(asic_reg::kMonitorReplies, asic_reg::kMonitorRepliesConfigured);
    bench.write(asic_reg::kMonitorResetDelay, asic_reg::kMonitorResetDelayConfigured);
    CHECK_EQ(period(), kRailAdcConversionSeconds);
    bench.write(asic_reg::kAdcPeriod, asic_reg::kAdcPeriodConfigured);
    CHECK_EQ(period(), kRailAdcConfiguredConversionSeconds);
    bench.asic.power_reset();
    CHECK_EQ(period(), kRailAdcConversionSeconds);
}

// ---------------------------------------------------------------------- the supply

TEST(supply_status_latches_until_read) {
    AsicBench bench;
    const auto read = [&bench] { return bench.read(kSupplyStatus); };
    bench.asic.on_ignition(true);
    CHECK_EQ(read(), 0x278u);  // the supply's rise
    CHECK_EQ(read(), 0u);
    constexpr std::pair<double, uint32_t> kLevels[] = {{13.5, 0},     {10.0, 0},     {9.75, 0x018}, {8.0, 0x018},
                                                       {7.75, 0x218}, {7.25, 0x238}, {6.48, 0x278}};
    for (const auto& [volts, bits] : kLevels) {
        bench.asic.on_battery(volts);
        CHECK_EQ(read(), bits);
        CHECK_EQ(read(), bits);  // it is still low
    }
    bench.asic.on_battery(13.5);
    CHECK_EQ(read(), 0x278u);
    CHECK_EQ(read(), 0u);
    bench.asic.on_battery(9.0);  // between two reads
    bench.asic.on_battery(13.5);
    CHECK_EQ(read(), 0x018u);
    CHECK_EQ(read(), 0u);

    bench.asic.on_ignition(false);  // a level
    CHECK_EQ(read(), 0x100u);
    CHECK_EQ(read(), 0x100u);
    bench.asic.on_ignition(true);

    // the reply to a write takes the latch too; with 0x001 written bit 5's threshold is higher
    bench.asic.power_reset();
    CHECK_EQ(bench.write(kSupplyStatus, 0x001), 0x278u);
    CHECK_EQ(read(), 0x001u);
    bench.asic.on_battery(7.75);
    bench.asic.on_battery(13.5);
    CHECK_EQ(bench.write(kSupplyStatus, 0x001), 0x239u);
    CHECK_EQ(read(), 0x001u);
    bench.asic.on_battery(8.0);
    CHECK_EQ(read(), 0x039u);
    bench.asic.on_battery(8.5);
    CHECK_EQ(read(), 0x039u);
    CHECK_EQ(read(), 0x019u);
}

TEST(over_voltage_latches) {
    AsicBench bench;
    const auto read = [&bench] { return bench.read(kSupplyStatus); };
    bench.asic.on_ignition(true);
    read();
    for (const double volts : {14.5, 16.0, 17.0, 17.51}) {
        bench.asic.on_battery(volts);
        CHECK_EQ(read(), 0u);
    }
    bench.asic.on_battery(17.76);
    CHECK_EQ(read(), 0x080u);
    bench.asic.on_battery(13.5);
    CHECK_EQ(read(), 0x080u);
    CHECK_EQ(read(), 0x080u);
    bench.write(kSupplyStatus, 0x001);
    CHECK_EQ(read(), 0x081u);
    bench.write(kSupplyStatus, 0x000);
    CHECK_EQ(read(), 0x080u);
    bench.asic.power_reset();
    CHECK_EQ(read(), 0x278u);
    CHECK_EQ(read(), 0u);
}

TEST(channels_against_the_battery) {
    AsicBench bench;
    struct Step {
        double volts;
        uint32_t battery;  // or one more
        uint32_t pump;     // at rest, likewise
    };
    for (const Step& step : {Step{8.993, 502, 5}, Step{9.99, 558, 6}, Step{10.98, 614, 7}, Step{11.99, 670, 7},
                             Step{13.49, 753, 8}, Step{14.50, 810, 9}, Step{15.99, 893, 10}}) {
        bench.asic.on_battery(step.volts);
        const uint32_t battery = bench.read(asic_reg::kBatteryAdc);
        CHECK(battery == step.battery || battery == step.battery + 1);
        const uint32_t pump = bench.read(asic_reg::kPumpMotorAdc);
        CHECK(pump == step.pump || pump == step.pump + 1);
        CHECK_EQ(bench.read(0x0B0), 877u);
        CHECK_EQ(bench.read(0x0F0), 512u);
    }
}

// ---------------------------------------------------------------------- levels from outside

TEST(power_up_levels) {
    AsicBench bench;
    bench.asic.on_ignition(true);
    for (const uint32_t address : {0x078u, 0x088u, 0x0C0u, 0x058u, 0x068u}) {
        CHECK_EQ(bench.read(address), 0x066u);
    }
    for (const uint32_t address : {0x0E0u, 0x080u, 0x070u, 0x0D0u, 0x0B8u}) {
        CHECK_EQ(uint32_t(bench.asic.fixed_register(address >> 3)), 0x398u);
    }
    bench.wait_ms(200);  // the sensors' test is over
    CHECK_EQ(bench.read(0x0E0), 0x398u);
    CHECK_EQ(bench.read(0x290), 0u);
    CHECK_EQ(bench.read(0x2C0), 0x0F8u);
    CHECK_EQ(bench.read(asic_reg::kBatteryAdc), 755u);
    CHECK_EQ(bench.read(asic_reg::kPadWearA), 0u);
    CHECK_EQ(bench.read(asic_reg::kPadWearB), 0u);
}

TEST(level_sequence) {
    AsicBench bench;
    constexpr uint32_t kLevels[] = {813, 127, 22, 107, 216, 35, 23, 107, 42, 103, 108, 107, 89, 108, 107, 790};
    for (size_t k = 0; k < 2 * std::size(kLevels); k++) {
        bench.at_ms(1000 + 10.0 * double(k) + 5);
        CHECK_EQ(bench.read(0x0C8), kLevels[(100 + k) % std::size(kLevels)]);
    }
    bench.asic.power_on(bench.now);
    CHECK_EQ(bench.read(0x0C8), kLevels[0]);
}

TEST(ramped_channel) {
    AsicBench bench;
    constexpr uint32_t kChannel = 0x088 >> 3;
    const auto read_at = [&](double ms) {
        bench.at_ms(ms);
        return bench.read(0x088);
    };
    bench.asic.ramp_fixed_register(kChannel, 10, 4, 100, 0, 0);
    CHECK_EQ(read_at(0), 140u);
    bench.asic.ramp_fixed_register(kChannel, 20, 4, 100, bench.ticks(1), bench.ticks(2));
    CHECK_EQ(read_at(1), 140u);
    CHECK_EQ(read_at(1.25), 150u);
    CHECK_EQ(read_at(1.5), 160u);
    CHECK_EQ(read_at(2), 180u);
    CHECK_EQ(read_at(3), 180u);
    CHECK_EQ(uint32_t(bench.asic.fixed_register(kChannel)), 180u);
    CHECK_EQ(uint32_t(bench.asic.ramped_reading(kChannel, bench.ticks(1.75))), 170u);
}

TEST(wheel_direction) {
    AsicBench bench;
    const auto all_read = [&bench](std::initializer_list<uint32_t> expected) {
        auto wheel = Asic::kWssStatusReg.begin();
        for (const uint32_t status : expected) {
            CHECK_EQ(bench.read(*wheel++), status);
        }
    };
    const auto turn = [&bench](double kmh) {
        for (int wheel = 0; wheel < 4; wheel++) {
            bench.asic.wheel_rotation(wheel, kmh);
        }
    };
    all_read({0x008, 0x018, 0x008, 0x018});  // before any rotation: forward
    turn(-8);
    all_read({0x018, 0x008, 0x018, 0x008});
    turn(0);
    all_read({0x018, 0x008, 0x018, 0x008});
    turn(20);
    all_read({0x008, 0x018, 0x008, 0x018});
    bench.asic.set_wss_forward_high(0xF);
    turn(20);
    all_read({0x018, 0x018, 0x018, 0x018});
    turn(-20);
    all_read({0x008, 0x008, 0x008, 0x008});
}

// ---------------------------------------------------------------------- faults

TEST(read_faults_on_one_register_compose) {
    AsicBench bench;
    bench.asic.set_fixed_register(0x068 >> 3, 0x155);
    bench.asic.set_read_fault(0x068 >> 3, 0x00F, 0x00A);
    CHECK_EQ(bench.read(0x068), 0x15Au);
    bench.asic.set_read_fault(0x068 >> 3, 0x0FC, 0x030);
    CHECK_EQ(bench.read(0x068), 0x132u);
    CHECK_EQ(bench.read(0x088), 0x066u);
    bench.asic.clear_read_faults();
    CHECK_EQ(bench.read(0x068), 0x155u);
}

TEST(fault_points_of_the_asic) {
    common::FaultList faults;
    AsicBench bench({.list = &faults, .prefix = "board"});
    common::FaultRecord status = fault("board.asic.status", common::EffectKind::Stuck, 1, 2);
    status.effect.mask = 0x010;
    status.effect.bits = 0x010;
    common::FaultRecord channel = fault("board.asic.reg", common::EffectKind::Stuck, 1, 2);
    channel.effect.select = 0x088 >> 3;
    channel.effect.bits = 0x3FF;
    common::FaultRecord node = fault("board.asic.reg", common::EffectKind::Stuck, 1, 2);
    node.effect.select = int((3 + 1) << 8 | asic_reg::kSenseMux >> 3);  // while the mux selects channel 3
    node.effect.mask = 0x200;
    node.effect.bits = 0x200;
    for (const common::FaultRecord& record : {status, channel, node}) {
        faults.attach(record);
    }
    faults.commit();
    const auto node_of = [&bench](uint32_t selection) {
        bench.write(asic_reg::kSenseMux, selection);
        bench.wait_ms(1);
        return bench.read(asic_reg::kSenseMux) & 0x200;
    };

    for (const auto& [second, active] : {std::pair{0, false}, std::pair{1, true}, std::pair{2, false}}) {
        faults.tick(second, common::FaultPhase::Inputs);
        CHECK_EQ(uint32_t(bench.asic.status_now()), active ? 0x310u : 0x300u);
        CHECK_EQ(bench.read(0x088), active ? 0x3FFu : 0x066u);
        CHECK_EQ(node_of(3), active ? 0x200u : 0u);
        CHECK_EQ(node_of(4), 0u);
    }
}

// ---------------------------------------------------------------------- the snapshot

TEST(snapshot_takes_back_the_levels) {
    AsicBench bench;
    constexpr uint32_t kLater = 0x3F8 >> 3;
    constexpr uint32_t kBattery = asic_reg::kBatteryAdc >> 3;
    bench.asic.ramp_fixed_register(0x088 >> 3, 10, 4, 100, 0, 0);
    bench.write(asic_reg::kSenseMux, 8);
    bench.write(asic_reg::kCanEnable, 0x090);
    std::vector<uint8_t> saved;
    bench.asic.save(saved);
    bench.asic.set_fixed_register(0, 0x123);
    bench.asic.set_fixed_register(kLater, 0x155);
    bench.asic.set_fixed_register(kBattery, 7);
    bench.asic.ramp_fixed_register(0x088 >> 3, 20, 4, 100, 0, 0);
    bench.write(asic_reg::kCanEnable, 0);

    const uint8_t* in = saved.data();
    bench.asic.load(in);
    CHECK(in == saved.data() + saved.size());
    CHECK_EQ(uint32_t(bench.asic.fixed_register(0)), 0u);
    CHECK_EQ(uint32_t(bench.asic.fixed_register(kLater)), 0u);
    CHECK_EQ(uint32_t(bench.asic.fixed_register(kBattery)), 755u);
    CHECK_EQ(bench.read(0x088), 140u);
    CHECK_EQ(uint32_t(bench.asic.register_value(asic_reg::kSenseMux >> 3)), 8u);
    CHECK(bench.asic.can_transceivers().level());
    CHECK_EQ(bench.read(asic_reg::kCanEnable), 0x0C0u);

    AsicBench faulty;
    faulty.asic.set_read_fault(0x068 >> 3, 0x00F, 0x00A);
    reload(faulty.asic, bench.asic);
    CHECK_EQ(bench.read(0x068), 0x06Au);
    CHECK(!bench.asic.can_transceivers().level());
    reload(AsicBench{}.asic, bench.asic);
    CHECK_EQ(bench.read(0x068), 0x066u);
}

TEST(effects_that_the_register_point_does_not_have) {
    ReadForce forced;
    common::Effect effect;
    effect.kind = common::EffectKind::Stuck;
    CHECK(!apply_effect(forced, effect, {}));  // no register
    effect.select = 4;
    effect.bits = 0x3FF;
    CHECK(apply_effect(forced, effect, {}));
    CHECK_EQ(uint32_t(forced.mask), 0x3FFu);
    effect.kind = common::EffectKind::Flip;
    CHECK(!apply_effect(forced, effect, {}));
}
