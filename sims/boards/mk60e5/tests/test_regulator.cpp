// The supply: the regulator alone, and with the microcontroller's reset block on a machine.
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "hand_clock.h"
#include "mcore/assembler.h"
#include "mcore/machine.h"
#include "mctest/test.h"
#include "mk60e5/board/eeprom.h"
#include "mk60e5/board/regulator.h"
#include "sc560002/map.h"
#include "sc560002/reset_controller.h"

using namespace sim;
using namespace sim::mk60e5;
using sc560002::ResetController;
using Kind = Regulator::EventKind;

namespace {

constexpr uint16_t kRelease = Regulator::kAsicHoldRelease;

struct Bench : test::HandClock {
    Regulator regulator;
    std::vector<std::string> heard;  // the nets, in order, with the time

    explicit Bench(const common::FaultSite& site = {}) : regulator(site) {
        regulator.connect_clock(clock());
        regulator.ignition().listen([this](bool on, uint64_t at) { hear("kl15", on ? 1 : 0, at); });
        regulator.rail().listen([this](double volts, uint64_t at) { hear("kl30", volts, at); });
        regulator.power_good().listen([this](bool good, uint64_t at) { hear("good", good ? 1 : 0, at); });
    }
    void hear(const std::string& net, double value, uint64_t at) {
        heard.push_back(net + " " + std::to_string(int(value * 100)) + " @" + std::to_string(at));
    }
    void set(double kl30, bool kl15) {
        regulator.set_inputs(kl30, kl15, now);
    }
    void release() {
        regulator.asic_write(Regulator::kAsicRegHoldIndex, kRelease);
    }
    std::vector<Kind> events() const {
        std::vector<Kind> kinds;
        for (const auto& event : regulator.log()) {
            kinds.push_back(event.kind);
        }
        return kinds;
    }
};

// A machine with a reset block that spins at 0x100.
struct Unit {
    mcore::Machine machine{{.code_size = 0x1'0000}};
    std::shared_ptr<Regulator> regulator = std::make_shared<Regulator>();
    std::shared_ptr<ResetController> reset = std::make_shared<ResetController>();

    Unit() {
        std::vector<uint8_t> rom(0x1'0000);
        mcore::store_be16(&rom[2], 0x100);
        mcore::store_be16(&rom[0x100], mcore::encode::br(0, 0));
        machine.mem.add_rom(0, rom, "flash");
        machine.mem.add_ram(sc560002::map::kRam, sc560002::map::kRamSize, "ram");
        machine.set_code(rom);
        regulator->connect_clock(machine.clock());
        reset->connect_power_good(regulator->power_good(), [this] { return uint32_t(regulator->event_count()); });
        reset->on_event = [this](sc560002::ResetEvent event, uint8_t cause) { regulator->note(event, cause); };
        machine.on_reset_request = [this](uint8_t cause) { reset->mcu_reset(cause); };
        machine.add(regulator);
        machine.add(reset, ResetController::placement());
        machine.reset(0);
    }
    uint32_t cause() {
        return machine.mem.read(sc560002::map::kReset + 1, 1);
    }
};

}  // namespace

TEST(thresholds) {
    Bench bench;
    const auto on_at = [&bench](double volts) {
        bench.set(volts, true);
        return bench.regulator.on();
    };
    CHECK(on_at(5.55));
    CHECK(on_at(5.5));
    CHECK(!on_at(5.45));
    CHECK(!on_at(5.8));
    CHECK(on_at(5.85));
    CHECK(on_at(5.5));
    CHECK_EQ(bench.regulator.kl30(), 5.5);
}

TEST(hold_and_ignition) {
    Bench bench;
    bench.release();  // KL15 is high
    bench.release();
    CHECK(bench.regulator.hold());
    CHECK_EQ(bench.regulator.refused_count(), 2u);
    bench.set(13.5, false);
    CHECK(bench.regulator.on());
    bench.regulator.asic_write(0x258 >> 3, kRelease);
    bench.regulator.asic_write(Regulator::kAsicRegHoldIndex, uint16_t(~kRelease));
    CHECK(bench.regulator.on());
    bench.regulator.asic_write(Regulator::kAsicRegHoldIndex, 0x30);
    CHECK(!bench.regulator.on());
    CHECK(!bench.regulator.hold());
    CHECK_EQ(bench.regulator.releases(), 1u);
    bench.release();  // off already
    CHECK_EQ(bench.regulator.releases(), 1u);
    bench.set(12.0, false);  // a battery alone does not start it
    CHECK(!bench.regulator.on());
    bench.set(12.0, true);
    CHECK(bench.regulator.on());
    CHECK(bench.regulator.hold());  // set again
    bench.set(3.0, false);
    bench.set(13.5, false);  // the hold does not outlive the supply
    CHECK(!bench.regulator.on());
    CHECK(bench.events() ==
          std::vector<Kind>({Kind::ReleaseRefused, Kind::HoldReleased, Kind::PowerOff, Kind::PowerOn, Kind::PowerOff}));
}

TEST(nets_take_the_time_and_order_of_the_change) {
    Bench bench;
    bench.regulator.init();
    bench.now = 900;
    bench.regulator.set_inputs(13.5, true, 850);  // no change
    bench.regulator.set_inputs(4.0, false, 880);
    bench.regulator.set_inputs(13.5, true, 890);
    CHECK(bench.heard == std::vector<std::string>({"kl15 100 @0", "kl30 1350 @0", "kl15 0 @880", "kl30 400 @880",
                                                   "good 0 @880", "kl15 100 @890", "kl30 1350 @890", "good 100 @890"}));
    CHECK_EQ(bench.regulator.log().at(0).t, 880 / double(bench.hz));
}

TEST(hold_fault) {
    common::FaultList faults;
    Bench bench({.list = &faults, .prefix = "board.regulator"});
    common::FaultRecord record{.path = "board.regulator.hold", .effect = {}, .activation = {}};
    record.effect.kind = common::EffectKind::Stuck;
    record.effect.value = 1;
    record.activation.until = 1;
    faults.attach(record);
    faults.tick(0, common::FaultPhase::Inputs);
    bench.set(13.5, false);
    bench.release();
    CHECK(bench.regulator.on());
    CHECK_EQ(bench.regulator.refused_count(), 1u);
    faults.tick(1, common::FaultPhase::Inputs);
    bench.release();
    CHECK(!bench.regulator.on());
}

TEST(cut_waits_for_a_write_into_its_block) {
    Bench bench;
    Regulator& regulator = bench.regulator;
    constexpr uint64_t kAt = 5000;
    regulator.write_cycle_started(kAt, kAt + 100, 0x510);  // nothing is armed
    CHECK_EQ(regulator.next_event(), kNever);
    regulator.cut_on_write(0, 0.5, 0.01, Regulator::EepromRange{.address = 0x510, .size = 0x2F0});
    regulator.write_cycle_started(kAt, kAt + 100, std::nullopt);
    regulator.write_cycle_started(kAt, kAt + 100, 0x50F);
    regulator.write_cycle_started(kAt, kAt + 100, 0x800);
    CHECK_EQ(regulator.next_event(), kNever);
    regulator.write_cycle_started(kAt, kAt + 100, 0x7FF);
    CHECK_EQ(regulator.next_event(), kAt + 50);
    regulator.write_cycle_started(kAt + 200, kAt + 300, 0x510);  // one cut only
    CHECK_EQ(regulator.next_event(), kAt + 50);
}

TEST(cut_lasts_from_its_own_time) {
    Bench bench;
    Regulator& regulator = bench.regulator;
    regulator.cut_on_write(0.001, 0.0, 0.01);
    regulator.write_cycle_started(bench.ticks(0.9), bench.ticks(5.9), 0);  // too soon
    CHECK_EQ(regulator.next_event(), kNever);
    const uint64_t at = bench.ticks(1);
    regulator.write_cycle_started(at, bench.ticks(6), std::nullopt);
    bench.now = at + 2000;
    regulator.sync(bench.now);
    CHECK_EQ(regulator.next_event(), at + bench.ticks(10));
    CHECK(!regulator.on());
    CHECK_EQ(regulator.rail().level(), 0.0);
    CHECK_EQ(regulator.kl30(), 13.5);
    bench.set(12.0, true);  // the battery does not come through the cut
    CHECK(!regulator.on());
    regulator.sync(at + bench.ticks(10));
    CHECK(regulator.on());
    CHECK_EQ(regulator.rail().level(), 12.0);
    CHECK_EQ(regulator.next_event(), kNever);
    CHECK_EQ(regulator.log().back().t, double(at + bench.ticks(10)) / double(bench.hz));
}

TEST(snapshot) {
    Bench bench;
    bench.regulator.cut_on_write(0, 0.25, 0.01, Regulator::EepromRange{.address = 0x10, .size = 0x10});
    bench.regulator.set_hold_stuck(true);
    bench.set(12.0, false);
    bench.release();
    std::vector<uint8_t> armed;
    bench.regulator.save(armed);
    bench.regulator.write_cycle_started(1000, 1400, 0x10);
    bench.regulator.sync(1100);
    std::vector<uint8_t> in_cut;
    bench.regulator.save(in_cut);

    Bench copy;
    const uint8_t* in = in_cut.data();
    copy.regulator.load(in);
    CHECK(in == in_cut.data() + in_cut.size());
    CHECK(copy.heard.empty());
    CHECK(!copy.regulator.power_good().level());
    CHECK(!copy.regulator.hold());
    CHECK(!copy.regulator.ignition().level());
    CHECK_EQ(copy.regulator.rail().level(), 0.0);
    CHECK_EQ(copy.regulator.next_event(), 1100 + bench.ticks(10));
    CHECK_EQ(copy.regulator.refused_count(), 1u);
    CHECK(copy.events() == bench.events());

    in = armed.data();
    copy.regulator.load(in);
    CHECK(copy.regulator.on());
    CHECK_EQ(copy.regulator.event_count(), 1u);
    copy.release();
    CHECK(copy.regulator.on());  // still stuck
    copy.regulator.write_cycle_started(1000, 1400, 0x0F);
    CHECK_EQ(copy.regulator.next_event(), kNever);
    copy.regulator.write_cycle_started(1000, 1400, 0x10);
    CHECK_EQ(copy.regulator.next_event(), 1100u);
}

TEST(log_keeps_the_first_events) {
    Bench bench;
    for (int i = 0; i < 1001; i++) {
        bench.regulator.note(Kind::Reset, uint8_t(i));
    }
    CHECK_EQ(bench.regulator.log().size(), 1000u);
    CHECK_EQ(bench.regulator.event_count(), 1001u);
}

// --------------------------------------------------------------------------------------------- with the reset block

TEST(power_on_ram_differs_after_the_log_is_full) {
    Unit unit;
    for (int i = 0; i < 1000; i++) {
        unit.regulator->note(Kind::Reset, 0);
    }
    const auto ram_after_a_power_cycle = [&unit] {
        unit.regulator->set_inputs(0, true, unit.machine.now());
        unit.regulator->set_inputs(13.5, true, unit.machine.now());
        return unit.machine.mem.read(sc560002::map::kRam + 0x100, 4);
    };
    const uint32_t ram = ram_after_a_power_cycle();
    CHECK(ram_after_a_power_cycle() != ram);
}

TEST(power_cycle_of_the_microcontroller) {
    Unit unit;
    Regulator& regulator = *unit.regulator;
    const uint32_t ram = sc560002::map::kRam + 0x100;
    unit.machine.mem.write(ram, 4, 0x1234'5678);
    regulator.set_inputs(13.5, false, unit.machine.now());
    CHECK(unit.machine.powered);
    regulator.asic_write(Regulator::kAsicRegHoldIndex, kRelease);
    CHECK(!unit.machine.powered);
    regulator.set_inputs(13.5, true, unit.machine.now());
    CHECK(unit.machine.powered);
    CHECK_EQ(unit.cause(), uint32_t(ResetController::kPor));
    CHECK(unit.machine.mem.read(ram, 4) != 0x1234'5678);
    unit.reset->pulse_reset(ResetController::kLoc);
    CHECK_EQ(regulator.log().back().kind, Kind::Reset);
    CHECK_EQ(regulator.log().back().cause, ResetController::kLoc);
    unit.reset->enter_bootloader();
    CHECK_EQ(regulator.log().back().kind, Kind::BootLoaderEntered);
}

// Due at one tick, the cut comes first: the regulator is ahead of the reset block in the machine.
TEST(cut_wins_over_a_reset_pulse_of_the_same_tick) {
    Unit unit;
    const uint64_t at = unit.machine.now() + 4998;
    uint64_t due = at;
    int taken = 0;
    unit.reset->connect_external_reset([&due] { return due; },
                                       [&] {
                                           due = kNever;
                                           taken++;
                                       });
    unit.regulator->cut_on_write(0, 0.0, 0.01);
    unit.regulator->write_cycle_started(at, at + 100, 0);
    unit.machine.run_until(at + 100);
    CHECK(!unit.machine.powered);
    CHECK_EQ(taken, 0);
    CHECK_EQ(unit.regulator->log().back().kind, Kind::PowerOff);
    unit.machine.run_until(at + unit.machine.cfg.tick_hz / 50);
    CHECK(unit.machine.powered);
}

// Joined as on the board: a write cycle cut at 3/4 leaves half of its bytes.
TEST(cut_splits_an_eeprom_write) {
    Unit unit;
    Eeprom ee;
    ee.connect_clock(unit.machine.clock());
    unit.regulator->power_good().listen([&ee](bool good, uint64_t now) { ee.on_power(good, now); });
    ee.on_cycle = [&unit](uint64_t start, uint64_t end, std::optional<uint32_t> address) {
        unit.regulator->write_cycle_started(start, end, address);
    };
    unit.regulator->cut_on_write(0, 0.75, 0.01);
    for (const auto& out : {std::vector<uint8_t>{0x06}, {0x02, 0x00, 0x40, 1, 2, 3, 4}}) {
        ee.begin();
        for (const uint8_t byte : out) {
            ee.xfer(byte, 8);
        }
        ee.end();
    }
    unit.machine.run_until(unit.machine.now() + unit.machine.cfg.tick_hz / 100);
    CHECK(!unit.machine.powered);
    const auto& cells = ee.cells();
    CHECK(std::vector<uint8_t>(cells.begin() + 0x40, cells.begin() + 0x44) == std::vector<uint8_t>({1, 2, 0, 0}));
}
