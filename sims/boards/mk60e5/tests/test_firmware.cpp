// A unit's own firmware in the car: it comes up, finds no fault that keeps it from braking, and its ABS stops the car
// with every wheel turning. On every engine the same run. Skips without --image.
#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <string>
#include <utility>

#include "images.h"
#include "mctest/test.h"
#include "mk60e5/top/spec.h"

using namespace sim;
using namespace sim::mk60e5;

namespace {

// Null, and the test counted as skipped, without --image.
std::unique_ptr<Mk60e5Board> board_or_skip(std::map<std::string, std::string> settings) {
    const std::string& path = test::kImage.value();
    if (path.empty()) {
        mctest::skip("no --image");
        return nullptr;
    }
    settings["image"] = path;
    return std::make_unique<Mk60e5Board>(common::BoardSettings{.values = std::move(settings)});
}

void run_to(Mk60e5Board& board, double seconds) {
    mcore::Machine& m = board.unit().ecu.machine();
    m.run_until(uint64_t(seconds * double(m.cfg.tick_hz)));
}

}  // namespace

TEST(it_starts_and_releases_its_outputs) {
    const auto board = board_or_skip({});
    if (!board) {
        return;
    }
    run_to(*board, 3);
    CHECK(board->unit().ecu.monitor->enabled(board->unit().ecu.machine().now()));
    CHECK(board->unit().ecu.valves->relay_closed());
    for (size_t port = 0; port < kBuses; port++) {
        CHECK_EQ(board->can_status(port).bit_rate, 500'000u);
        CHECK(board->can_status(port).sent > 100);
    }
}

TEST(its_abs_stops_the_car_without_a_locked_wheel) {
    const auto board = board_or_skip({{"speed", "100"}});
    if (!board) {
        return;
    }
    Car& car = *board->unit().car;
    car.inputs.cruise_kmh = 100;
    run_to(*board, 5);
    car.inputs.brake_pedal = 1;
    uint64_t locked_ms = 0;
    double distance_m = 0;
    bool valves_worked = false;
    for (int ms = 1; ms <= 5000 && car.speed_kmh() > 1; ms++) {
        run_to(*board, 5 + ms / 1000.0);
        distance_m += car.speed_kmh() / 3.6 / 1000;
        for (const Wheel wheel : kWheels) {
            if (car.speed_kmh() > 20 && car.vehicle().wheel_kmh(wheel) < 0.2 * car.speed_kmh()) {
                locked_ms++;
            }
            valves_worked |= board->unit().ecu.valves->coil_amps(int(index_of(wheel))) > 0.2;
        }
    }
    CHECK(car.speed_kmh() <= 1);
    CHECK(valves_worked);
    CHECK(locked_ms < 20);
    CHECK(distance_m > 30 && distance_m < 42);
}

TEST(every_engine_runs_it_alike) {
    const auto run = [](const char* engine) -> std::pair<uint64_t, std::vector<uint8_t>> {
        const auto board = board_or_skip({{"engine", engine}, {"speed", "60"}});
        if (!board) {
            return {};
        }
        board->unit().car->inputs.brake_pedal = 0.6;
        run_to(*board, 1.5);
        mcore::Machine& m = board->unit().ecu.machine();
        std::vector<uint8_t> ram(sc560002::map::kRamSize);
        m.peek(sc560002::map::kRam, ram);
        return {m.core_cycles(), ram};
    };
    const auto jit = run("jit");
    CHECK(run("block") == jit);
    CHECK(run("interp") == jit);
}
