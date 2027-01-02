// The board's wiring: what reaches which chip, and who hears of a supply, a reset or an error. The program does
// nothing; the chips have tests of their own.
#include <array>
#include <cstdint>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "ecu_bench.h"
#include "mk60e5/board/eeprom_image.h"

using namespace sim;
using namespace sim::mk60e5;
using namespace sim::mk60e5::test;
using sc560002::Port;

namespace {

constexpr uint32_t kCanOn = asic_reg::kCanEnableBits;
constexpr double kBattery = 13.5;

bool transceiver_on(EcuBench& bench, size_t n) {
    return bench.ecu.soc.can[n]->controller().transceiver_on();
}

}  // namespace

TEST(without_a_boot_loader_the_application_starts) {
    EcuBench bench;
    CHECK_EQ(bench.ecu.machine().cpu.cr[mcore::control::kVbr], Ecu::kApplication);
    CHECK_EQ(bench.ecu.machine().cpu.pc, Ecu::kApplication + 0x200);
    CHECK_EQ(bench.ecu.machine().core_hz(), 24'000'000u);
}

TEST(a_boot_loader_runs_first_from_the_chips_own_reset_state) {
    CHECK(has_boot_loader(idle_images(0)));
    CHECK(!has_boot_loader(idle_images()));
    CHECK(!has_boot_loader({}));
    EcuBench bench({.images = idle_images(0), .boot_loader = true});
    CHECK_EQ(bench.ecu.machine().cpu.cr[mcore::control::kVbr], 0u);
    CHECK_EQ(bench.ecu.machine().cpu.pc, 0x200u);
    CHECK_EQ(bench.ecu.machine().core_hz(), 12'000'000u);
}

TEST(the_eeprom_answers_at_its_select_and_keeps_what_is_written) {
    EcuBench bench({.images = idle_images(), .eeprom = {0x11, 0x22}});
    constexpr uint32_t kRead = 3;
    constexpr uint32_t kWrite = 2;
    constexpr uint32_t kEnable = 6;
    const auto first = bench.transfer(spi_select::kEeprom, 8, {kRead, 0, 0, 0, 0, 0});
    CHECK_EQ(first[3], 0x11u);
    CHECK_EQ(first[4], 0x22u);
    CHECK_EQ(first[5], 0xFFu);

    bench.transfer(spi_select::kEeprom, 8, {kEnable});
    bench.transfer(spi_select::kEeprom, 8, {kWrite, 0x01, 0x40, 0x5A});
    bench.run_ms(6);
    CHECK_EQ(bench.transfer(spi_select::kEeprom, 8, {kRead, 0x01, 0x40, 0})[3], 0x5Au);
    bench.ecu.power_cycle();
    bench.run_ms(1);
    CHECK_EQ(bench.transfer(spi_select::kEeprom, 8, {kRead, 0x01, 0x40, 0})[3], 0x5Au);
}

TEST(a_latched_pattern_reaches_the_valves) {
    EcuBench bench;
    bench.transfer(spi_select::kValveLatch, 16, {0x0A5});
    CHECK_EQ(bench.ecu.latch->last(), 0x0A5);
}

TEST(an_error_between_the_two_frames_of_a_challenge_is_seen) {
    const auto state_after = [](bool error) {
        EcuBench bench;
        const auto challenge = [&](uint8_t value) {
            bench.run_ms(10);
            bench.write(map::kQspi, 2, 0xC000);
            const std::array<uint8_t, 2> words{0, value};
            for (uint32_t k = 0; k < words.size(); k++) {
                bench.write(map::kQspi + 0x400 + 2 * k, 2, words[k]);
                bench.write(map::kQspi + 0x480 + 4 * k, 4, (k == 0 ? 0x4000'0000u : 0u) | 0x8'00FE);
            }
            bench.write(map::kQspi + 0x0C, 2, 1);
            bench.write(map::kQspi + 0x08, 2, 0x8200);
            if (error) {
                // an error of the error unit, as the program provokes it, and its flag cleared again
                bench.write(map::kErrorFlagsF5 + 0x104, 4, 1);
                bench.write(map::kErrorFlagsF5 + 0x104, 4, bench.read(map::kErrorInjection + 0x0C, 4));
                bench.write(map::kErrorFlagsD5, 4, 7);
            }
            for (int poll = 0; poll < 100 && (bench.read(map::kQspi + 0x10, 2) & 0x200) == 0; poll++) {
                bench.run_ms(0.01);
            }
            bench.write(map::kQspi + 0x10, 2, 0x300);
        };
        challenge(SafetyMonitor::kSeedA);
        challenge(SafetyMonitor::kSeedB);
        const uint8_t first = SafetyMonitor::lfsr_next(SafetyMonitor::kSeedB, 0);
        challenge(first);
        // the first that is refused without an error
        challenge(SafetyMonitor::lfsr_next(first, SafetyMonitor::kSeedB >> 3 & 1));
        return bench.ecu.monitor->enabled(bench.now());
    };
    CHECK(state_after(true));
    CHECK(!state_after(false));
}

TEST(one_register_switches_both_can_transceivers) {
    EcuBench bench;
    CHECK(!transceiver_on(bench, 0));
    CHECK(!transceiver_on(bench, 1));
    bench.write_asic(asic_reg::kCanEnable, kCanOn);
    CHECK(transceiver_on(bench, 0));
    CHECK(transceiver_on(bench, 1));
    bench.ecu.power_cycle();
    CHECK(!transceiver_on(bench, 0));
    CHECK(!transceiver_on(bench, 1));
}

TEST(the_switches_have_their_levels_at_rest) {
    EcuBench bench;
    CHECK_EQ(bench.pins(Port::A), 0x16u);
    CHECK_EQ(bench.pins(Port::B), 0x00u);
    CHECK_EQ(bench.pins(Port::C), 0x12u);
    CHECK_EQ(bench.pins(Port::D), 0x90u);
}

TEST(the_ignition_shows_on_two_ports) {
    EcuBench bench;
    bench.ecu.regulator->set_inputs(kBattery, false, bench.now());
    CHECK_EQ(bench.pins(Port::A), 0x06u);
    CHECK_EQ(bench.pins(Port::C), 0x02u);
    bench.ecu.regulator->set_inputs(kBattery, true, bench.now());
    CHECK_EQ(bench.pins(Port::A), 0x16u);
    CHECK_EQ(bench.pins(Port::C), 0x12u);
}

TEST(the_program_supplies_the_sensor_cluster) {
    EcuBench bench;
    CHECK(!bench.ecu.sensor_cluster_supplied());
    bench.drive_port_d(port_pin::kClusterSupply, port_pin::kClusterSupply);
    CHECK(bench.ecu.sensor_cluster_supplied());
    bench.drive_port_d(port_pin::kClusterSupply, 0);
    CHECK(!bench.ecu.sensor_cluster_supplied());
}

TEST(two_pins_of_port_d_are_the_relay_drivers_command_port) {
    EcuBench bench;
    CHECK(!bench.ecu.valves->stage_enabled());
    bench.relay_command(RelayDriverPort::kReleaseCommand);
    bench.relay_command(RelayDriverPort::kZeroCommand);
    CHECK(bench.ecu.valves->stage_enabled());
    bench.relay_command(RelayDriverPort::kShutCommand);
    CHECK(!bench.ecu.valves->stage_enabled());
}

TEST(the_self_hold_keeps_the_supply_until_the_program_releases_it) {
    EcuBench bench;
    bench.ecu.regulator->set_inputs(kBattery, false, bench.now());
    bench.run_ms(10);
    CHECK(bench.ecu.machine().powered);
    bench.write_asic(asic_reg::kHold, Regulator::kAsicHoldRelease);
    CHECK(!bench.ecu.regulator->on());
    CHECK(!bench.ecu.machine().powered);
    bench.ecu.regulator->set_inputs(kBattery, true, bench.now());
    bench.run_ms(10);
    CHECK(bench.ecu.machine().powered);
}

TEST(a_power_cycle_starts_every_chip_anew) {
    EcuBench bench;
    bench.write(map::kRam, 4, 0x1234'5678);
    bench.transfer(spi_select::kValveLatch, 16, {0xFFF});
    bench.write_asic(asic_reg::kCanEnable, kCanOn);
    bench.drive_port_d(port_pin::kClusterSupply, port_pin::kClusterSupply);
    bench.relay_command(RelayDriverPort::kReleaseCommand);
    bench.relay_command(RelayDriverPort::kZeroCommand);

    bench.ecu.power_cycle();
    bench.run_ms(10);
    CHECK(bench.ecu.machine().powered);
    CHECK(bench.ecu.regulator->kl15());
    CHECK_EQ(bench.ecu.regulator->kl30(), kBattery);
    CHECK(bench.read(map::kRam, 4) != 0x1234'5678u);
    CHECK_EQ(bench.ecu.latch->last(), 0);
    CHECK(!bench.ecu.sensor_cluster_supplied());
    CHECK(!bench.ecu.valves->stage_enabled());
    CHECK_EQ(bench.read(map::kReset + 1, 1), uint32_t(sc560002::ResetController::kPor));
}

TEST(a_reset_of_the_microcontroller_leaves_the_other_chips) {
    EcuBench bench;
    bench.transfer(spi_select::kValveLatch, 16, {0xFFF});
    bench.write_asic(asic_reg::kCanEnable, kCanOn);
    bench.write(map::kReset, 1, 0x80);
    bench.run_ms(10);
    CHECK_EQ(bench.read(map::kReset + 1, 1), uint32_t(sc560002::ResetController::kSoft));
    CHECK_EQ(bench.ecu.latch->last(), 0xFFF);
    CHECK(transceiver_on(bench, 0));
    CHECK(bench.ecu.regulator->log().back().kind == Regulator::EventKind::Reset);
}

TEST(the_fault_points_have_these_paths) {
    EcuBench bench;
    std::set<std::string> paths;
    for (const common::FaultPointBase* point : bench.ecu.faults.points()) {
        mctest::check(paths.insert(point->path()).second, point->path());
    }
    for (const char* path : {"board.regulator.hold", "board.monitor.challenge", "board.asic.reg", "board.asic.status",
                             "board.latch.readback", "board.valves.relay", "board.valves.pump", "soc.kline"}) {
        mctest::check(paths.contains(path), path);
    }
}

TEST(a_restored_snapshot_goes_on_as_the_run_did) {
    EcuBench bench;
    bench.write_asic(asic_reg::kCanEnable, kCanOn);
    const auto taken = bench.ecu.machine().snapshot();
    const auto run_on = [&bench] {
        bench.transfer(spi_select::kValveLatch, 16, {0x003});
        bench.run_ms(3);
        return std::pair(bench.transfer(spi_select::kAsic, 10, {asic_reg::kCanEnable, 0}),
                         bench.ecu.machine().core_cycles());
    };
    const auto first = run_on();
    bench.ecu.power_cycle();
    bench.run_ms(5);
    bench.ecu.machine().restore(taken);
    CHECK(transceiver_on(bench, 0));
    CHECK_EQ(bench.ecu.latch->last(), 0);
    CHECK(run_on() == first);
}

TEST(a_taught_eeprom_has_the_programs_defaults_and_the_cars_data) {
    std::vector<uint8_t> data_flash(0x1'0000, 0xFF);
    data_flash[kEepromDefaultsOffset + 0x005] = 0x42;
    data_flash[kEepromDefaultsOffset + 0x0EB] = 0x00;  // where the VIN is: the car's wins
    const std::vector<uint8_t> cells = taught_eeprom(data_flash);
    CHECK_EQ(cells.size(), size_t{Eeprom::kSizeBytes});
    CHECK_EQ(cells[0x005], eeprom_cell(0x42));
    CHECK_EQ(cells[0x006], 0xFF);  // no default: erased
    for (size_t k = 0; k < kVinTail.size(); k++) {
        CHECK_EQ(cells[0x0EB + k], eeprom_cell(uint8_t(kVinTail[k])));
    }
    // a valve record: its check byte, the complement of it, and the data that the check is of
    for (const auto& [at, size] : {std::pair(0x281u, 32u), std::pair(0x2A3u, 40u)}) {
        uint8_t check = 0;
        for (uint32_t k = 0; k < size; k++) {
            check ^= uint8_t(eeprom_cell(cells[at + 2 + k]) + 1);
        }
        CHECK_EQ(eeprom_cell(cells[at]), check);
        CHECK_EQ(cells[at + 1], check);
    }
    CHECK_EQ(taught_eeprom({}).size(), size_t{Eeprom::kSizeBytes});
}
