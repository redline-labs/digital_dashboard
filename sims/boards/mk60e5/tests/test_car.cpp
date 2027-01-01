// The car on the unit's connectors, with a program that does nothing: what it sends, drives and obeys.
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "ecu_bench.h"
#include "mk60e5/top/car.h"

using namespace sim;
using namespace sim::mk60e5;
using namespace sim::mk60e5::test;
using sc560002::Port;

namespace {

// Counts the frames on a bus, by identifier.
class Listener final : public common::CanNode {
   public:
    bool receive(const common::CanFrame& frame, const common::CanNode&, uint64_t) override {
        count[frame.id]++;
        last[frame.id] = frame;
        return true;
    }
    std::map<uint32_t, int> count;
    std::map<uint32_t, common::CanFrame> last;
};

struct CarBench : EcuBench {
    std::array<Listener, 2> bus;
    std::shared_ptr<Car> car;

    explicit CarBench(const CarConfig& config = {}) : car(std::make_shared<Car>(ecu, config)) {
        for (size_t n = 0; n < bus.size(); n++) {
            ecu.soc.can_bus[n].attach(bus[n]);
        }
        ecu.machine().add(car);
    }
    void supply_cluster() {
        drive_port_d(port_pin::kClusterSupply, port_pin::kClusterSupply);
    }
    uint32_t asic(uint32_t address) {
        return transfer(spi_select::kAsic, 10, {address, 0})[1];
    }
};

}  // namespace

TEST(each_frame_is_sent_by_its_period) {
    CarBench bench;
    bench.run_ms(999);
    for (const CarFrame& frame : kCarFrames) {
        if (frame.sender == Neighbour::SensorCluster) {
            continue;
        }
        const int expected = int((999'000 - frame.first_us) / frame.period_us) + 1;
        mctest::check(bench.bus[size_t(frame.bus)].count[frame.id] == expected, std::to_string(frame.id));
    }
}

TEST(the_sensor_cluster_sends_once_the_unit_supplies_it_and_it_is_warm) {
    CarBench bench;
    Listener& f_can = bench.bus[size_t(Bus::FCan)];
    const double warm_up_ms = SensorCluster::kWarmUpSeconds * 1000;
    bench.run_ms(600);  // past the first frames' time
    CHECK_EQ(f_can.count[can_id::kYawAndLateral], 0);
    bench.supply_cluster();
    bench.run_ms(warm_up_ms - 5);
    CHECK_EQ(f_can.count[can_id::kYawAndLateral], 0);
    bench.run_ms(50);
    const int sent = f_can.count[can_id::kYawAndLateral];
    CHECK(sent > 0);
    bench.drive_port_d(port_pin::kClusterSupply, 0);
    bench.run_ms(50);
    CHECK(f_can.count[can_id::kYawAndLateral] <= sent + 1);
}

TEST(a_neighbour_switched_off_sends_nothing_and_the_others_go_on) {
    CarBench bench;
    CHECK(bench.car->sending(Neighbour::Dme));
    bench.car->set_sending(Neighbour::Dme, false);
    bench.run_ms(500);
    for (const CarFrame& frame : kCarFrames) {
        if (frame.sender == Neighbour::Dme) {
            CHECK_EQ(bench.bus[size_t(frame.bus)].count[frame.id], 0);
        }
    }
    CHECK(bench.bus[size_t(Bus::PtCan)].count[can_id::kGearbox] > 0);
    bench.car->set_sending(Neighbour::Dme, true);
    bench.run_ms(50);
    CHECK(bench.bus[size_t(Bus::PtCan)].count[can_id::kEngineTorque] > 0);
}

TEST(without_the_ignition_most_ecus_are_silent) {
    CarBench bench;
    bench.car->inputs.ignition = false;
    bench.run_ms(1000);
    for (const CarFrame& frame : kCarFrames) {
        if (frame.sender != Neighbour::SensorCluster) {
            mctest::check((bench.bus[size_t(frame.bus)].count[frame.id] > 0) == frame.sent_without_ignition,
                          std::to_string(frame.id));
        }
    }
    CHECK_EQ(bench.bus[size_t(Bus::PtCan)].last[can_id::kTerminalStatus].data[0] & 0x0F, 0);
}

TEST(the_switches_follow_the_driver) {
    CarBench bench;
    bench.run_ms(2);
    CHECK_EQ(bench.pins(Port::A), 0x16u);
    CHECK_EQ(bench.pins(Port::C), 0x12u);
    bench.car->inputs.brake_pedal = 0.1;
    bench.car->inputs.dsc_button = true;
    bench.car->inputs.parking_brake = true;
    bench.run_ms(2);
    CHECK_EQ(bench.pins(Port::A), 0x15u);
    CHECK_EQ(bench.pins(Port::C), 0x10u);
    bench.car->inputs.ignition = false;
    bench.run_ms(2);
    CHECK_EQ(bench.pins(Port::A), 0x05u);
    CHECK_EQ(bench.pins(Port::C), 0x00u);
}

TEST(the_battery_and_the_ignition_are_the_units_supply) {
    CarBench bench;
    bench.car->inputs.battery_volts = 4;
    bench.run_ms(2);
    CHECK(!bench.ecu.machine().powered);
    bench.car->inputs.battery_volts = 12;
    bench.run_ms(20);
    CHECK(bench.ecu.machine().powered);
    CHECK_EQ(bench.ecu.regulator->kl30(), 12.0);
}

TEST(the_wheel_sensors_give_the_wheels_speed) {
    constexpr double kKmh = 100;
    CarBench bench({.speed_kmh = kKmh});
    const auto edges = [&bench] {
        std::array<uint64_t, 4> out{};
        const auto inputs = bench.ecu.wheel_speed_inputs();
        for (size_t k = 0; k < out.size(); k++) {
            out[k] = inputs[k].timer->edge_count(inputs[k].channel);
        }
        return out;
    };
    bench.run_ms(10);
    const auto before = edges();
    bench.run_ms(500);
    const auto after = edges();
    const double expected = bench.car->speed_kmh() / 3.6 / 1.990 * 48 * 2 * 0.5;
    for (size_t k = 0; k < after.size(); k++) {
        mctest::check(std::abs(double(after[k] - before[k]) - expected) < expected * 0.02, std::to_string(k));
    }
}

TEST(the_pressure_sensors_follow_the_pedal) {
    CarBench bench;
    constexpr uint32_t kMaster = 0x078;
    constexpr uint32_t kMasterInverted = 0x0E0;
    constexpr uint32_t kFrontLeft = 0x088;
    bench.run_ms(300);  // the ASIC's own test of the sensors is over
    const uint32_t master = bench.asic(kMaster);
    const uint32_t inverted = bench.asic(kMasterInverted);
    const uint32_t wheel = bench.asic(kFrontLeft);
    bench.car->inputs.brake_pedal = 0.5;
    bench.run_ms(300);
    CHECK(bench.asic(kMaster) > master + 50);
    CHECK(bench.asic(kMasterInverted) < inverted - 50);
    CHECK(bench.asic(kFrontLeft) > wheel + 50);
}

TEST(the_brakes_stop_the_car) {
    CarBench bench({.speed_kmh = 50});
    bench.car->inputs.brake_pedal = 0.3;
    bench.run_ms(4000);
    CHECK(std::abs(bench.car->speed_kmh()) < 0.5);
}

TEST(a_driver_who_holds_a_speed_reaches_it) {
    CarBench bench({.speed_kmh = 60});
    bench.car->inputs.cruise_kmh = 70;
    bench.run_ms(8000);
    CHECK(std::abs(bench.car->speed_kmh() - 70) < 2);
}

TEST(a_restored_snapshot_goes_on_as_the_run_did) {
    CarBench bench({.speed_kmh = 80});
    bench.supply_cluster();
    bench.car->inputs.steering_deg = 30;
    bench.run_ms(700);
    const auto taken = bench.ecu.machine().snapshot();
    const auto run_on = [&bench] {
        bench.run_ms(300);
        const auto& body = bench.car->vehicle().state().body;
        return std::tuple(body.vx, body.yaw_rate, bench.car->frames_sent(), bench.car->engine().rpm());
    };
    const auto first = run_on();
    bench.car->inputs.brake_pedal = 1;
    bench.car->set_sending(Neighbour::Dme, false);
    bench.run_ms(100);
    bench.ecu.machine().restore(taken);
    CHECK_EQ(bench.car->inputs.brake_pedal, 0.0);
    CHECK(bench.car->sending(Neighbour::Dme));
    CHECK(run_on() == first);
}

TEST(an_input_that_is_not_a_number_stops_the_run) {
    CarBench bench({.speed_kmh = 50});
    bench.car->inputs.steering_deg = std::numeric_limits<double>::quiet_NaN();
    bool refused = false;
    try {
        bench.run_ms(50);
    } catch (const std::runtime_error&) {
        refused = true;
    }
    CHECK(refused);
}

TEST(a_clock_that_has_no_whole_microseconds_is_refused) {
    Ecu ecu({.machine = {.tick_hz = 32'768'000}, .images = idle_images()});
    bool refused = false;
    try {
        const Car car(ecu);
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    CHECK(refused);
}
