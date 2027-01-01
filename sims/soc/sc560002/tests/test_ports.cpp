// The ports: latch, direction and pins, the board's levels, and a pin that a fault holds.
#include <array>
#include <cstdint>
#include <memory>
#include <tuple>
#include <vector>

#include "common/faults.h"
#include "sc560002/map.h"
#include "sc560002/ports.h"
#include "serial_bench.h"

using namespace sim;
using namespace sim::sc560002;
using namespace sim::sc560002::test;

namespace {

constexpr uint32_t kLatch = map::kPorts;
constexpr uint32_t kDirection = map::kPorts + 0x0C;
constexpr uint32_t kPins = map::kPorts + 0x18;
constexpr uint32_t kClear = map::kPorts + 0x24;
constexpr std::array<uint8_t, 4> kLevels = {0x16, 0x00, 0x12, 0x90};

struct PortsBench : BareMachine {
    common::FaultList faults;
    std::shared_ptr<Ports> ports;

    PortsBench() {
        ports = std::make_shared<Ports>(kLevels, common::FaultSite{&faults, "soc.ports"});
        m.add(ports, Ports::placement(map::kPorts));
    }
    uint32_t read(uint32_t address, unsigned size = 1) {
        return m.mem.read(address, size);
    }
    void write(uint32_t address, uint32_t value, unsigned size = 1) {
        m.mem.write(address, size, value);
    }
    void stick(unsigned port, uint32_t mask, uint32_t bits, double from, double until) {
        common::FaultRecord fault;
        fault.path = "soc.ports.in[" + std::to_string(port) + "]";
        fault.effect.kind = common::EffectKind::Stuck;
        fault.effect.mask = mask;
        fault.effect.bits = bits;
        fault.activation.from = from;
        fault.activation.until = until;
        faults.attach(fault);
    }
};

}  // namespace

// An input shows the board's level, an output its latch.
TEST(ports_pins_show_the_latch_or_the_board) {
    PortsBench b;
    CHECK_EQ(b.read(kPins, 4), 0x1600'1290u);
    b.write(kLatch, 0xA5);
    CHECK_EQ(b.read(kPins), 0x16u);
    b.write(kDirection, 0xF0);
    CHECK_EQ(b.read(kPins), 0xA6u);
    CHECK_EQ(b.read(kLatch), 0xA5u);

    b.ports->set_input(Port::A, 0x06, false);
    b.ports->set_input(Port::A, 0x40, false);  // an output
    CHECK_EQ(b.read(kPins), 0xA0u);
    b.ports->set_input(Port::A, 0x01, true);
    CHECK_EQ(b.read(kPins), 0xA1u);
    CHECK_EQ(b.ports->pins(Port::A), 0xA1);
    CHECK_EQ(b.read(kPins + 2), 0x12u);
}

// Writes at the pins set latch bits, those at the clear registers clear them, for each port its own byte.
TEST(ports_set_and_clear_registers) {
    PortsBench b;
    b.write(kLatch, 0x0102'0408, 4);
    b.write(kPins, 0x8080'8080, 4);
    CHECK_EQ(b.read(kLatch, 4), 0x8182'8488u);
    b.write(kPins, 0x8080'8080, 4);  // they are set already
    CHECK_EQ(b.read(kLatch, 4), 0x8182'8488u);
    b.write(kClear, 0x7FFF'FF0F, 4);
    CHECK_EQ(b.read(kLatch, 4), 0x0182'8408u);
    b.write(kClear + 1, 0x0F);
    CHECK_EQ(b.read(kLatch, 4), 0x0102'8408u);
}

// A fault holds its pins, inputs and outputs, for its time; then the level is the board's again.
TEST(ports_fault_releases) {
    PortsBench b;
    b.ports->set_input(Port::A, 0x01, true);
    b.stick(0, 0x01, 0x00, 0.5, 1.0);
    b.stick(2, 0x12, 0x02, 0.5, 1.5);
    b.write(kDirection + 2, 0x10);
    b.write(kLatch + 2, 0x10);
    const auto pins_at = [&](double seconds) {
        b.faults.tick(seconds, common::FaultPhase::Inputs);
        return std::pair{b.read(kPins), b.read(kPins + 2)};
    };
    CHECK((pins_at(0.2) == std::pair{0x17u, 0x12u}));
    CHECK((pins_at(0.7) == std::pair{0x16u, 0x02u}));
    CHECK_EQ(b.read(kLatch + 2), 0x10u);
    CHECK((pins_at(1.2) == std::pair{0x17u, 0x02u}));
    CHECK((pins_at(1.6) == std::pair{0x17u, 0x12u}));
}

// The board hears of pins that a write or a reset changes, once for a port, with the others' as they are then.
TEST(ports_tell_the_board_of_changed_pins) {
    PortsBench b;
    using Change = std::tuple<Port, int, int>;
    std::vector<Change> changes;
    b.ports->on_pins = [&](Port port, uint8_t before, uint8_t after) { changes.emplace_back(port, before, after); };

    b.write(kLatch + 3, 0x40);
    CHECK(changes.empty());
    b.write(kDirection + 3, 0x60);
    CHECK((changes == std::vector<Change>{{Port::D, 0x90, 0xD0}}));
    b.write(kLatch + 3, 0x20);
    CHECK((changes.back() == Change{Port::D, 0xD0, 0xB0}));
    b.ports->set_input(Port::D, 0x10, false);
    CHECK_EQ(changes.size(), 2u);  // the board's own doing

    changes.clear();
    b.write(kDirection, 0x0100'00FF, 4);
    CHECK((changes == std::vector<Change>{{Port::D, 0xA0, 0x20}}));  // A's pin 0 was low already

    changes.clear();
    b.m.reset(0);
    CHECK((changes == std::vector<Change>{{Port::D, 0x20, 0x80}}));
    b.m.reset(0);
    CHECK_EQ(changes.size(), 1u);
}

// A pin that is held has no edge, whatever the latch does.
TEST(ports_held_pin_does_not_change) {
    PortsBench b;
    b.stick(3, 0x40, 0x40, 0.0, 1.0);
    b.faults.tick(0.5, common::FaultPhase::Inputs);
    int changes = 0;
    b.ports->on_pins = [&](Port, uint8_t, uint8_t) { changes++; };
    b.write(kDirection + 3, 0x40);
    b.write(kLatch + 3, 0x40);
    b.write(kLatch + 3, 0x00);
    CHECK_EQ(changes, 0);
    CHECK_EQ(b.read(kPins + 3), 0xD0u);
}

// A reset clears the registers, not what the board drives.
TEST(ports_reset_keeps_the_levels_of_the_board) {
    PortsBench b;
    b.ports->set_input(Port::C, 0x10, false);
    b.write(kDirection, 0xFFFF'FFFF, 4);
    b.write(kLatch, 0xFFFF'FFFF, 4);
    b.m.reset(0);
    CHECK_EQ(b.read(kLatch, 4), 0u);
    CHECK_EQ(b.read(kDirection, 4), 0u);
    CHECK_EQ(b.read(kPins, 4), 0x1600'0290u);
}

// The rest of the page is storage, and says so.
TEST(ports_unknown_registers_warn) {
    LogCapture log;
    PortsBench b;
    b.write(map::kPorts + 0x30, 0);
    CHECK(!log.contains("+0x30"));  // it held that already
    b.write(map::kPorts + 0x30, 0x5A);
    CHECK(log.contains("write of 0x5a to +0x30"));
    CHECK_EQ(b.read(map::kPorts + 0x30), 0x5Au);
    CHECK(log.contains("read of +0x30"));
    b.write(map::kPorts + 0x1234, 0x77);
    CHECK_EQ(b.read(map::kPorts + 0x1234), 0x77u);
}

TEST(ports_snapshot) {
    PortsBench b;
    b.write(kDirection, 0x0F);
    b.write(kLatch, 0x05);
    b.ports->set_input(Port::A, 0x80, true);
    b.stick(1, 0x01, 0x01, 0.0, 1.0);
    b.faults.tick(0.5, common::FaultPhase::Inputs);
    const uint32_t pins = b.read(kPins, 4);
    CHECK_EQ(pins, 0x9501'1290u);
    std::vector<uint8_t> snapshot;
    b.ports->save(snapshot);

    b.write(kLatch, 0x0A);
    b.ports->set_input(Port::A, 0xF0, false);
    b.faults.tick(1.5, common::FaultPhase::Inputs);
    CHECK_EQ(b.read(kPins, 4), 0x0A00'1290u);
    const uint8_t* in = snapshot.data();
    b.ports->load(in);
    CHECK_EQ(in - snapshot.data(), ptrdiff_t(snapshot.size()));
    CHECK_EQ(b.read(kPins, 4), pins);
}
