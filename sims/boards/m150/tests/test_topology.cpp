// The M150's topology has the counts the hardware description has and answers lookups; that its names resolve is checked
// when it compiles (board/topology/check.h), and here that those checks find what they are for.
#include <array>
#include <string_view>

#include "m150/board/topology/check.h"
#include "m150/board/topology/topology.h"
#include "mctest/test.h"

using namespace sim::m150::topology;

namespace {

// A topology small enough to break one name at a time.
struct Tiny {
    std::array<Property, 1> properties{};
    std::array<Argument, 1> arguments{};
    std::array<Function, 2> functions{};
    std::array<Method, 1> methods{};
    std::array<FeatureDef, 1> features{};
    std::array<IoType, 1> io_types{};
    std::array<DeviceType, 1> device_types{};
    std::array<Connector, 1> connectors{};
    std::array<Pin, 1> pins{};
    std::array<SubIo, 1> parts{};
    std::array<Io, 2> ios{};
    std::array<MethodRef, 1> modes{{{Feature::Ain, "absolute"}}};
    std::array<DeviceChannel, 2> channels{{{Feature::Ain, 0, "AV1"}, {Feature::Ain, 1, "AV_ALL"}}};
    std::array<DeviceGroup, 1> groups{};
    std::array<Device, 1> devices{};
    std::array<Event, 2> events{};

    constexpr Tiny() {
        properties[0].id = "volts";
        arguments[0] = {"value", "volts"};
        functions[0].code = "dev";
        functions[0].index = 7;
        functions[0].arguments = arguments;
        functions[0].return_type = "property";
        functions[0].return_property = "volts";
        functions[1].code = "usr";
        functions[1].index = kNoIndex;
        methods[0].feature = Feature::Ain;
        methods[0].id = "absolute";
        methods[0].properties = properties;
        methods[0].functions = functions;
        features[0].feature = Feature::Ain;
        features[0].methods = methods;
        io_types[0].id = "AV";
        device_types[0].id = "adc";
        connectors[0].id = "A";
        pins[0] = {"A", 3};
        parts[0].io = "AV1";
        ios[0].id = "AV1";
        ios[0].group = "AV_ALL";
        ios[0].io_type = "AV";
        ios[0].pins = pins;
        ios[1].id = "AV_PAIR";
        ios[1].io_type = "AV";
        ios[1].parts = parts;
        groups[0] = {modes, channels};
        devices[0] = {"adc", groups};
        events[0].period_s = 1.0;
        events[1].period_s = 0.001;
        events[1].index = 1;
    }
    Tiny(const Tiny&) = delete;  // its tables point into it
    Tiny& operator=(const Tiny&) = delete;

    constexpr Topology topology() const {
        Topology t{};
        t.io_types = io_types;
        t.features = features;
        t.device_types = device_types;
        t.board.connectors = connectors;
        t.board.ios = ios;
        t.board.devices = devices;
        t.board.events = events;
        return t;
    }
};

// Whether `rule` still holds after `damage`.
template <class Rule, class Damage>
constexpr bool holds(Rule rule, Damage damage) {
    Tiny tiny;
    damage(tiny);
    return rule(tiny.topology());
}
constexpr auto kNothing = [](Tiny&) {};

static_assert(holds(ios_resolve, kNothing));
static_assert(!holds(ios_resolve, [](Tiny& t) { t.ios[1].id = "AV1"; }));
static_assert(!holds(ios_resolve, [](Tiny& t) { t.ios[0].io_type = "AW"; }));
static_assert(!holds(ios_resolve, [](Tiny& t) { t.ios[0].io_type = ""; }));
static_assert(!holds(ios_resolve, [](Tiny& t) { t.pins[0].connector = "B"; }));
static_assert(!holds(ios_resolve, [](Tiny& t) { t.pins[0].position = 0; }));
static_assert(!holds(ios_resolve, [](Tiny& t) { t.parts[0].io = "AV2"; }));

static_assert(holds(devices_resolve, kNothing));
static_assert(!holds(devices_resolve, [](Tiny& t) { t.devices[0].device_type = "dac"; }));
static_assert(!holds(devices_resolve, [](Tiny& t) { t.modes[0].method = "relative"; }));
static_assert(!holds(devices_resolve, [](Tiny& t) { t.modes[0].feature = Feature::Din; }));
static_assert(!holds(devices_resolve, [](Tiny& t) { t.channels[1].io = "AV_SOME"; }));
static_assert(!holds(devices_resolve, [](Tiny& t) { t.channels[1].io = ""; }));  // the pair has no group, which is not one
static_assert(!holds(devices_resolve, [](Tiny& t) { t.channels[0].index = -1; }));

static_assert(holds(functions_are_sound, kNothing));
static_assert(!holds(functions_are_sound, [](Tiny& t) { t.functions[1].index = 7; }));
static_assert(!holds(functions_are_sound, [](Tiny& t) { t.functions[0].index = 0x100; }));
static_assert(!holds(functions_are_sound, [](Tiny& t) { t.functions[0].index = kNoIndex; }));
static_assert(!holds(functions_are_sound, [](Tiny& t) { t.functions[1].code = "lib"; }));
static_assert(!holds(functions_are_sound, [](Tiny& t) { t.arguments[0].property = "amps"; }));
static_assert(!holds(functions_are_sound, [](Tiny& t) { t.arguments[0].type = "in"; }));
static_assert(!holds(functions_are_sound, [](Tiny& t) { t.functions[0].return_property = "amps"; }));
static_assert(!holds(functions_are_sound, [](Tiny& t) { t.methods[0].feature = Feature::Din; }));

static_assert(holds(events_are_the_trigger_bits, kNothing));
static_assert(!holds(events_are_the_trigger_bits, [](Tiny& t) { t.events[1].index = 2; }));
static_assert(!holds(events_are_the_trigger_bits, [](Tiny& t) { t.events[1].period_s = 1.0; }));

}  // namespace

TEST(topology_m150_board_identity_and_counts) {
    const Topology& t = m150();
    CHECK(t.board.id == "ecu120");
    CHECK(t.board.display == "M150");
    CHECK_EQ(t.board.board, 5);
    CHECK(t.characteristic("sys_clock") == "125000000");
    CHECK(t.characteristic("sys_tick_shift") == "8");
    CHECK(t.characteristic("nonexistent").empty());
    CHECK_EQ(t.board.connectors.size(), 4);
    CHECK_EQ(t.board.ios.size(), 287);
    CHECK_EQ(t.board.devices.size(), 5);
    CHECK_EQ(t.board.events.size(), 10);
    CHECK_EQ(t.board.event_hooks.size(), 4);
    CHECK_EQ(t.io_types.size(), 35);
    CHECK_EQ(t.features.size(), 5);
    CHECK_EQ(t.device_types.size(), 5);
    CHECK_EQ(t.memory_sections.size(), 4);
}

TEST(topology_m150_lookups) {
    const Topology& t = m150();
    CHECK(t.io("INJ_PH1") != nullptr && t.io("INJ_PH1")->io_type == "INJ_PH");
    CHECK(t.io("NO_SUCH_IO") == nullptr);
    CHECK(t.device_type("tpu") != nullptr && t.device_type("tpu")->magic == 'd');
    CHECK(t.has_group("CAN1") && t.io("CAN1_HI") != nullptr && t.io("CAN1_HI")->group == "CAN1");
    CHECK(!t.has_group("") && !t.has_group("NO_SUCH_GROUP"));
    size_t channels = 0;
    for (const Device& d : t.board.devices) {
        for (const DeviceGroup& g : d.groups) {
            channels += g.channels.size();
        }
    }
    CHECK(channels > 287);  // an I/O may be served by more than one device (a bridge's ADC and its outputs)
}

TEST(topology_m150_functions_by_number) {
    const Topology& t = m150();
    size_t functions = 0;
    size_t numbered = 0;
    for (const FeatureDef& def : t.features) {
        for (const Method& m : def.methods) {
            for (const Function& f : m.functions) {
                functions++;
                numbered += f.index != kNoIndex ? 1 : 0;
            }
        }
    }
    CHECK_EQ(functions, 76);
    CHECK_EQ(numbered, 72);
    const Method* owner = nullptr;
    const Function* f = t.function(2, &owner);
    CHECK(f != nullptr && f->suffix == "periodic_cfg" && owner != nullptr && owner->id == "periodic");
    CHECK(t.function(kNoIndex) == nullptr);
    CHECK(t.function(0) == nullptr);
}

TEST(topology_m150_events) {
    const Topology& t = m150();
    CHECK(t.board.events[0].id == "1S" && t.board.events[0].index == 0);
    CHECK(t.board.events[9].id == "1MS" && t.board.events[9].index == 9 && t.board.events[9].period_s == 0.001);
}
