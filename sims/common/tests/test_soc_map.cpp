// The checks a SoC's tables are held to: each finds the mistake it is for, at compile time, and passes what is right.
#include <array>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

#include "common/registers.h"
#include "common/soc_map.h"
#include "mctest/test.h"

using namespace sim::common;

namespace {

enum class Module : uint8_t { Uart, Timer };

struct Claimed {
    uint32_t first, last;
    constexpr AddressRange range() const {
        return {first, uint64_t{last} - first + 1};
    }
};

using Ranges2 = std::array<AddressRange, 2>;

constexpr auto kWindows = std::to_array<Window<Module>>({{Module::Uart, 0x1000, 0x1000}, {Module::Timer, 0x3000, 0x1000}});
constexpr auto kStubs = std::to_array<StubWindow>({{.name = "adc", .base = 0x2000, .size = 0x1000}});
constexpr auto kClaims = std::to_array<Claimed>({{0x4000, 0x4001}});

// adjacent, from tables of every shape, in no order
static_assert(ranges_of(kWindows, kStubs, kClaims) ==
              std::array<AddressRange, 4>{{{0x1000, 0x1000}, {0x3000, 0x1000}, {0x2000, 0x1000}, {0x4000, 2}}});
static_assert(are_disjoint(ranges_of(kWindows, kStubs, kClaims)));
// one byte of overlap, either way round; one inside another; the same one twice
static_assert(!are_disjoint(Ranges2{{{0x1000, 0x1001}, {0x2000, 0x1000}}}));
static_assert(!are_disjoint(Ranges2{{{0x2000, 0x1000}, {0x1000, 0x1001}}}));
static_assert(!are_disjoint(Ranges2{{{0x1000, 0x1000}, {0x1800, 0x10}}}));
static_assert(!are_disjoint(Ranges2{{{0x1000, 0x1000}, {0x1000, 0x1000}}}));
// a range inside the first of three, past the second: sorting alone would hide it from a check of neighbours' bases
static_assert(!are_disjoint(std::array<AddressRange, 3>{{{0, 0x100}, {0x10, 0x10}, {0x80, 0x10}}}));
// empty, up to the top of the address space, past it, past a smaller limit
static_assert(!are_disjoint(std::array<AddressRange, 1>{{{0x1000, 0}}}));
static_assert(are_disjoint(std::array<AddressRange, 1>{{{0xFFFF'F000, 0x1000}}}));
static_assert(!are_disjoint(std::array<AddressRange, 1>{{{0xFFFF'F000, 0x1001}}}));
static_assert(!are_disjoint(std::array<AddressRange, 1>{{{0xFFFF, 2}}}, 0x1'0000));

static_assert(are_aligned(ranges_of(kWindows), 0x1000));
static_assert(!are_aligned(Ranges2{{{0x1000, 0x1000}, {0x2010, 0x1000}}}, 0x1000));
static_assert(!are_aligned(Ranges2{{{0x1000, 0x1000}, {0x2000, 0x10}}}, 0x1000));

static_assert(are_clear_of(ranges_of(kWindows), ranges_of(kStubs)));
static_assert(!are_clear_of(ranges_of(kWindows), std::array<AddressRange, 1>{{{0x3FFF, 1}}}));
static_assert(!are_clear_of(ranges_of(kWindows), std::array<AddressRange, 1>{{{0, 0x1'0000}}}));

static_assert(has_every_module(kWindows, Module::Timer));
static_assert(!has_every_module(std::array{kWindows[0], kWindows[0]}, Module::Timer));

struct Soc {
    std::array<IrqLine, 3> uart;
    IrqLine timer;
};
using Routes = std::array<IrqRoute<Soc>, 2>;
constexpr auto kUartLine = [](Soc& s, size_t k) -> IrqLine& { return s.uart.at(k); };
constexpr auto kTimerLine = [](Soc& s, size_t) -> IrqLine& { return s.timer; };
constexpr Routes kRoutes{{{4, 3, kUartLine}, {7, 1, kTimerLine}}};

static_assert(sources_are_sound(kRoutes, 4, 8));
static_assert(!sources_are_sound(kRoutes, 5, 8));  // below the controller's first
static_assert(!sources_are_sound(kRoutes, 4, 7));  // past its last
static_assert(!sources_are_sound(Routes{{{4, 3, kUartLine}, {6, 1, kTimerLine}}}, 0, 8));  // the last of a run, taken
static_assert(!sources_are_sound(Routes{{{4, 0, kUartLine}, {7, 1, kTimerLine}}}, 0, 8));
static_assert(!sources_are_sound(Routes{{{4, 3, kUartLine}, {-1, 1, kTimerLine}}}, 0, 8));
static_assert(!sources_are_sound(Routes{{{4, 3, kUartLine}, {7, 1, nullptr}}}, 0, 8));

struct Sink final : IrqSink {
    void set_line(int src, bool on) override {
        seen.emplace_back(src, on);
    }
    std::vector<std::pair<int, bool>> seen;
};

}  // namespace

TEST(soc_map_connects_each_line_to_its_source) {
    Soc soc;
    Sink sink;
    connect<Soc>(kRoutes, soc, sink);
    soc.uart[2].set(true, 0);
    soc.timer.set(true, 0);
    soc.uart[0].set(false, 0);
    const std::vector<std::pair<int, bool>> want = {{6, true}, {7, true}, {4, false}};
    CHECK(sink.seen == want);
}

TEST(soc_map_refuses_a_line_with_two_sources) {
    constexpr Routes twice{{{4, 1, kTimerLine}, {5, 1, kTimerLine}}};
    static_assert(sources_are_sound(twice, 0, 8));
    Soc soc;
    Sink sink;
    bool refused = false;
    try {
        connect<Soc>(twice, soc, sink);
    } catch (const std::logic_error&) {
        refused = true;
    }
    CHECK(refused);
}

TEST(soc_map_a_stub_is_what_its_row_says) {
    static constexpr RegisterValue kFixed[] = {{0x04, 0x8}};
    static constexpr RegisterValue kClears[] = {{0x08, 0x2}};
    StubModule<std::endian::little> stub(
        StubWindow{.name = "pll", .base = 0, .size = 0x10, .fixed = kFixed, .self_clearing = kClears, .log_writes = false});
    CHECK(stub.name() == "pll");
    CHECK(!stub.log_writes);
    stub.write(0x04, 4, 0);
    CHECK_EQ(stub.read(0x04, 4), 0x8u);
    stub.write(0x08, 4, 0x3);
    CHECK_EQ(stub.read(0x08, 4), 0x1u);
    stub.write(0x0C, 4, 0x1234);
    CHECK_EQ(stub.read(0x0C, 4), 0x1234u);
}
