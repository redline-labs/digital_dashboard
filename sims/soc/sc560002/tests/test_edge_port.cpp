// The edge port: its registers, the edges that set a flag, and the interrupt requests.
#include <cstdint>
#include <memory>
#include <set>
#include <vector>

#include "sc560002/edge_port.h"
#include "sc560002/map.h"
#include "serial_bench.h"

using namespace sim;
using namespace sim::sc560002;
using namespace sim::sc560002::test;

namespace {

constexpr uint32_t kAssignment = map::kEdgePort;
constexpr uint32_t kDirection = map::kEdgePort + 2;
constexpr uint32_t kEnable = map::kEdgePort + 3;
constexpr uint32_t kData = map::kEdgePort + 4;
constexpr uint32_t kPins = map::kEdgePort + 5;
constexpr uint32_t kFlags = map::kEdgePort + 6;

struct EdgeBench : BareMachine {
    Requests irqs;
    std::shared_ptr<EdgePort> port = std::make_shared<EdgePort>(uint8_t(0x07));

    EdgeBench() {
        port->connect_irq(irqs);
        m.add(port, EdgePort::placement(map::kEdgePort));
    }
    uint32_t read(uint32_t address, unsigned size = 1) {
        return m.mem.read(address, size);
    }
    void write(uint32_t address, uint32_t value, unsigned size = 1) {
        m.mem.write(address, size, value);
    }
};

}  // namespace

// Three pins have bits. The pins' register takes no write and no error; past the flags nothing answers.
TEST(edge_port_registers) {
    EdgeBench b;
    CHECK_EQ(b.read(kData, 2), 0x0007u);
    b.write(kDirection, 0xFF);
    b.write(kData, 0xFD);
    CHECK_EQ(b.read(kDirection), 0x07u);
    CHECK_EQ(b.read(kData), 0x05u);
    CHECK_EQ(b.read(kPins), 0x05u);
    b.write(kPins, 0x00);
    CHECK_EQ(b.read(kPins), 0x05u);
    CHECK_EQ(b.m.mem.bad_accesses.count(), 0u);

    b.write(kAssignment, 0xFFFF, 2);
    CHECK_EQ(b.read(kAssignment, 2), 0x003Fu);
    b.write(kAssignment, 0x002A'07F8, 4);
    CHECK_EQ(b.read(kAssignment, 4), 0x002A'0700u);

    CHECK_EQ(b.read(kFlags, 2), 0u);
    b.write(kFlags + 1, 1);
    CHECK_EQ(b.m.mem.bad_accesses.count(BadAccessKind::BeyondRegisters), 2u);

    b.m.reset(0);
    CHECK_EQ(b.read(kAssignment, 4), 0u);
    CHECK_EQ(b.read(kData, 2), 0x0007u);
}

// The first four bytes are for supervisors only.
TEST(edge_port_placement) {
    const mcore::Placement placement = EdgePort::placement(map::kEdgePort);
    CHECK_EQ(placement.base, map::kEdgePort);
    CHECK_EQ(placement.size, map::kPage);
    CHECK_EQ(placement.supervisor.size(), 1u);
    CHECK_EQ(placement.supervisor[0].begin, 0u);
    CHECK_EQ(placement.supervisor[0].end, 4u);
}

TEST(edge_port_edges_set_flags) {
    EdgeBench b;
    b.write(kAssignment, 0b11'10'01, 2);  // pin 0 rising, 1 falling, 2 both
    for (unsigned pin = 0; pin < 3; pin++) {
        b.port->set_input(pin, false);
    }
    CHECK_EQ(b.port->flags(), 0b110);
    b.write(kFlags, 0x02);
    CHECK_EQ(b.port->flags(), 0b100);
    for (unsigned pin = 0; pin < 3; pin++) {
        b.port->set_input(pin, true);
    }
    CHECK_EQ(b.read(kFlags), 0b101u);
    b.write(kFlags, 0xFF);
    CHECK_EQ(b.port->flags(), 0);

    b.write(kAssignment, 0b00'00'01, 2);  // pins 1 and 2 for a level: no flags
    b.port->set_input(1, false);
    b.port->set_input(2, false);
    CHECK_EQ(b.port->flags(), 0);

    b.write(kDirection, 0x01);  // pin 0 falls to the latch's 0, then is driven high
    CHECK_EQ(b.port->flags(), 0);
    b.write(kData, 0x01);
    CHECK_EQ(b.port->flags(), 0x01);
}

TEST(edge_port_interrupt_requests) {
    EdgeBench b;
    b.write(kAssignment, 0b00'00'01, 2);  // pin 0 rising, 1 and 2 low level
    b.write(kEnable, 0x01);
    b.port->set_input(0, false);  // low, which is nothing to a pin for edges
    CHECK_EQ(b.port->requests(), 0);
    b.write(kEnable, 0x00);
    b.port->set_input(0, true);
    CHECK_EQ(b.port->requests(), 0);
    b.write(kEnable, 0x01);
    CHECK_EQ(b.port->requests(), 0x01);
    CHECK((b.irqs.raised == std::set{51}));
    b.write(kFlags, 0x01);
    CHECK_EQ(b.port->requests(), 0);
    CHECK(b.irqs.raised.empty());

    b.write(kEnable, 0x07);
    b.port->set_input(1, false);
    CHECK_EQ(b.port->requests(), 0x02);
    CHECK((b.irqs.raised == std::set{52}));
    b.port->set_input(1, true);
    CHECK(b.irqs.raised.empty());

    b.write(kDirection, 0x04);  // pin 2 an output, whose latch is low
    CHECK_EQ(b.port->requests(), 0x04);
    CHECK((b.irqs.raised == std::set{53}));
    b.m.reset(0);
    CHECK(b.irqs.raised.empty());
}

// A reset takes the pins back to the board's levels without an edge, and the board's levels stay.
TEST(edge_port_reset_is_no_edge) {
    EdgeBench b;
    b.port->set_input(1, false);
    b.write(kAssignment, 0x3F, 2);
    b.write(kDirection, 0x07);
    CHECK_EQ(b.port->pins(), 0);
    CHECK(b.port->flags() != 0);
    b.m.reset(0);
    CHECK_EQ(b.port->pins(), 0b101);
    CHECK_EQ(b.port->flags(), 0);
}

TEST(edge_port_snapshot) {
    EdgeBench b;
    b.write(kAssignment, 0x0026, 2);
    b.write(kEnable, 0x05);
    b.write(kDirection, 0x04);
    b.port->set_input(0, false);
    b.write(kData, 0x04);
    const uint32_t registers = b.read(kAssignment, 4);
    const uint32_t rest = b.read(kData, 2) << 8 | b.read(kFlags);
    CHECK_EQ(b.port->flags(), 0x05);
    std::vector<uint8_t> snapshot;
    b.port->save(snapshot);
    b.m.reset(0);
    b.port->set_input(0, true);
    const uint8_t* in = snapshot.data();
    b.port->load(in);
    CHECK_EQ(in - snapshot.data(), ptrdiff_t(snapshot.size()));
    CHECK_EQ(b.read(kAssignment, 4), registers);
    CHECK_EQ(b.read(kData, 2) << 8 | b.read(kFlags), rest);
}
