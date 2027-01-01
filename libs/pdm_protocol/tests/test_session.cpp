// The read-only session: the frames themselves, discovery, connecting, reading, a bus that loses things, and the
// session's own refusals.
#include "fake_unit.h"
#include "mctest/test.h"
#include "pdm_protocol/read_session.h"

using namespace pdm_protocol;
using namespace std::chrono_literals;
using fake::error_of;
using fake::Unit;

namespace
{

// A beacon as the firmware (run in the simulator, serial number 1) put it on the bus, and the request that connects to it.
constexpr std::array<uint8_t, 7> kBeacon { 0x03, 0x11, 0x00, 0x01, 0x3F, 0x3E, 0x00 };
static_assert(wire::parse_beacon(wire::discovery_identifier(kBeacon), kBeacon)
              == wire::Beacon { .serial = 1, .nodes = { 0x3F, 0x3E } });
static_assert(!wire::parse_beacon(wire::discovery_identifier(kBeacon) ^ 1, kBeacon));
static_assert(!wire::parse_beacon(wire::kDiscovery, std::span(kBeacon).first(6)));
static_assert(!wire::parse_beacon(wire::discovery_identifier(wire::kProbe), wire::kProbe)); // another tool's probe
static_assert(wire::read_request(wire::Region::Config, 0x1234, 0x0438, 5)
              == wire::Payload { 7, 0, 0x12, 0x34, 0x04, 0x38, 1, 5 });
static_assert(!wire::parse_response(std::array<uint8_t, 2> { 14, 0 }));
static_assert(wire::parse_response(std::array<uint8_t, 3> { 14, 7, 9 })->status == 9);
static_assert(wire::kSessionNodes.rx != wire::kIdleNodes.rx && wire::kSessionNodes.rx < 0x80 && wire::kSessionNodes.tx < 0x80);

struct Connected
{
    Unit unit;
    ReadSession session { unit, 100ms };
    Connected() { session.connect(1717); }
};

bool is_data(const helpers::CanFrame& f)
{
    return !f.isExtended && (f.id & 15) < 8;
}

} // namespace

TEST(session_discovers_connects_and_reads)
{
    Unit unit;
    const auto found = discover(unit, 2s);
    CHECK_EQ(found.size(), 1);
    CHECK_EQ(found[0].serial, 1717);
    ReadSession session(unit);
    session.connect(found[0].serial, found[0].nodes);
    CHECK(unit.nodes == wire::kSessionNodes);
    // Around the unit's block of eight frames, and the pieces this reads in.
    for (const size_t length : std::initializer_list<size_t> { 1, 2, 3, 8, 9, 56, 57, 63, 64, 65, 128, 0x800, 0x801, 0x1234 })
    {
        mctest::check(session.read_memory(0x8000, length) == unit.copy(0x8000, 0x8000 + length),
            "memory, " + std::to_string(length) + " bytes");
        mctest::check(session.read(wire::Region::Config, 7, length) == unit.copy(0x1E27, 0x1E27 + length),
            "configuration, " + std::to_string(length) + " bytes");
    }
    CHECK_EQ(session.retries(), 0);
    CHECK(session.read_memory(0x8000, 0).empty());
}

TEST(session_finds_a_unit_that_says_nothing)
{
    // The first probe only wakes it.
    for (const int lost : { 0, 1, 2 })
    {
        Unit unit;
        unit.beacons = false;
        int probes = 0;
        unit.to_unit = [&](helpers::CanFrame&) { return probes++ >= lost; };
        CHECK_EQ(discover(unit, 2s).size(), 1);
    }
    Unit unit;
    unit.beacons = false;
    unit.to_unit = [](helpers::CanFrame&) { return false; };
    CHECK(discover(unit, 2s).empty());
    CHECK_EQ(unit.heard.size(), 4);
    for (const auto& f : unit.heard)
    {
        CHECK(f.isExtended);
    }
}

TEST(session_discovery_stops_at_the_unit_it_wants)
{
    Unit unit;
    const Duration before = unit.now();
    CHECK_EQ(discover(unit, 10s, 1717).size(), 1);
    CHECK(unit.now() - before < 1s);
    CHECK_EQ(discover(unit, 3s, 1).size(), 1); // all it found, which is not that one
}

TEST(session_connects_whatever_state_the_unit_is_in)
{
    for (const wire::Nodes nodes : { wire::kIdleNodes, wire::kSessionNodes, wire::Nodes { 0x3E, 0x3F } })
    {
        Unit unit;
        unit.nodes = nodes;
        ReadSession session(unit);
        session.connect(1717, nodes);
        CHECK(unit.nodes == wire::kSessionNodes);
        session.connect(1717); // and once more
    }
    // Asleep: the first frame wakes it and is lost.
    Unit unit;
    int frames = 0;
    unit.to_unit = [&](helpers::CanFrame&) { return frames++ > 0; };
    ReadSession session(unit);
    session.connect(1717);
    CHECK(unit.nodes == wire::kSessionNodes);
}

TEST(session_does_not_connect_to_another_unit)
{
    Unit unit;
    ReadSession session(unit);
    CHECK_EQ(error_of([&] { session.connect(1718); }), "PDM 1718 does not answer");
    CHECK(unit.nodes == wire::kIdleNodes);
}

TEST(session_sends_only_requests_that_change_nothing)
{
    Connected c;
    (void)c.session.read_ranges(default_ranges());
    (void)c.session.info();
    (void)c.session.halt_reason();
    (void)c.session.is_locked();
    (void)c.session.read_config();
    c.session.disconnect();
    for (const auto& f : c.unit.heard)
    {
        const uint32_t type = f.id & 0x0F;
        mctest::check(type == 8 || type == 9 || type == 14, "only connect, read and flow control go out");
        CHECK(!f.isExtended);
        CHECK(f.len <= 8);
    }
    CHECK_EQ(c.unit.heard.size(), c.session.sent().size());
    CHECK_EQ(c.unit.erases + c.unit.bytes_programmed, 0);
}

TEST(session_refuses_unsafe_reads_without_sending)
{
    Connected c;
    const size_t before = c.unit.heard.size();
    const auto refuses = [&](uint16_t address, size_t length) {
        return error_of([&] { (void)c.session.read_memory(address, length); }).contains("refused");
    };
    CHECK(refuses(0x0000, 16));      // the register window
    CHECK(refuses(0x0440, 16));      // between RAM-1 and the factory block
    CHECK(refuses(0x7FF0, 32));      // from one flash array into the other
    CHECK(refuses(0xFE00, 16));      // the SIM registers
    CHECK(refuses(0xFF89, 0x78));    // past the end
    CHECK(refuses(0x8000, 0x10000)); // all the way round
    CHECK(refuses(0x8000, size_t { 1 } << 32));
    CHECK(error_of([&] { (void)c.session.read(wire::Region::Memory, 0, 16); }).contains("refused"));
    CHECK_EQ(c.unit.heard.size(), before);
}

TEST(session_reads_again_what_got_lost)
{
    // Every frame of this read, one at a time: requests, data, flow control, the response.
    for (int lose = 0; lose < 45; ++lose)
    {
        Connected c;
        int n = 0;
        const auto bus = [&](helpers::CanFrame&) { return n++ != lose; };
        c.unit.to_unit = bus;
        c.unit.from_unit = bus;
        mctest::check(c.session.read_memory(0x8000, 0x100) == c.unit.copy(0x8000, 0x8100), "frame " + std::to_string(lose));
        CHECK_EQ(c.session.retries(), lose < 38 ? 1 : 0); // 32 data, 4 flow control, request and response
    }
}

TEST(session_gives_up)
{
    Connected c;
    c.unit.from_unit = [](helpers::CanFrame& f) { return !is_data(f); };
    CHECK_EQ(error_of([&] { (void)c.session.read_memory(0x8000, 40); }), "the PDM sent 0 bytes of 40");
    CHECK_EQ(c.session.retries(), 3);
    c.unit.from_unit = [](helpers::CanFrame&) { return false; };
    CHECK_EQ(error_of([&] { (void)c.session.read_memory(0x8000, 100); }), "the PDM does not answer");
}

TEST(session_notices_a_misbehaving_unit)
{
    {
        Connected c;
        c.unit.from_unit = [](helpers::CanFrame& f) {
            f.id ^= is_data(f) ? 1U : 0U; // frames in the wrong order
            return true;
        };
        CHECK_EQ(error_of([&] { (void)c.session.read_memory(0x8000, 100); }), "lost a frame from the PDM");
    }
    {
        Connected c;
        c.unit.from_unit = [](helpers::CanFrame& f) {
            f.len = is_data(f) ? 8 : f.len; // more than asked
            return true;
        };
        CHECK(error_of([&] { (void)c.session.read_memory(0x8000, 9); }).contains("more than the 9 bytes"));
    }
    for (const auto& [status, text] : { std::pair<uint8_t, std::string_view> { 2, "no such region" }, { 5, "address not allowed" },
             { 9, "locked" }, { 77, "error 77" } })
    {
        Connected c;
        c.unit.from_unit = [status](helpers::CanFrame& f) {
            f.data[2] = (f.id & 15) == 15 ? status : f.data[2];
            return true;
        };
        CHECK(error_of([&] { (void)c.session.read_memory(0x8000, 100); }).contains(text));
        CHECK_EQ(c.session.retries(), 0); // it would say the same again
    }
}

TEST(session_ignores_other_traffic)
{
    Unit unit;
    unit.chatter = true;
    CHECK_EQ(discover(unit, 2s).size(), 1);
    ReadSession session(unit);
    session.connect(1717);
    CHECK(session.read_memory(0x8000, 200) == unit.copy(0x8000, 0x80C8));
    CHECK_EQ(session.retries(), 0);
}

TEST(session_says_what_the_unit_is)
{
    using pdm_config::PdmType;
    Connected c;
    UnitInfo info = c.session.info();
    CHECK_EQ(info.serial, 1717);
    CHECK_EQ(info.firmware, "PDM V1.91U");
    CHECK_EQ(info.revision, 3);
    CHECK(info.type == PdmType::Pdm32);
    for (const auto& [number, type] : { std::pair { 1, PdmType::Pdm16 }, std::pair { 2, PdmType::Pdm30 }, std::pair { 3, PdmType::Pdm15 } })
    {
        c.unit.memory[0x0463] = static_cast<uint8_t>(number);
        CHECK(c.session.info().type == type);
    }
    c.unit.memory[0x0463] = 9;
    CHECK(!c.session.info().type);
    c.unit.memory[0x0463] = 0xFF;
    CHECK(!c.session.info().type);
    for (const auto& [name, type] : { std::pair { "PDM32", PdmType::Pdm32 }, std::pair { "PDM16", PdmType::Pdm16 },
             std::pair { "PDM30", PdmType::Pdm30 }, std::pair { "PDM15", PdmType::Pdm15 } })
    {
        c.unit.put(0x046A, std::string_view(name));
        CHECK(c.session.info().type == type);
    }

    CHECK_EQ(c.session.halt_reason(), "");
    c.unit.reason = 4;
    CHECK_EQ(c.session.halt_reason(), "configuration checksum error");
    c.unit.reason = 99;
    CHECK_EQ(c.session.halt_reason(), "error 99");
    CHECK(!c.session.is_locked());
    c.unit.unlock_flags = 0xFD;
    CHECK(c.session.is_locked());
    CHECK_EQ(error_of([&] { (void)c.session.read_config(); }), "the PDM is locked with a password");
}

TEST(session_reads_the_configuration_and_what_is_stored_behind_it)
{
    Connected c;
    const size_t length = pdm_config::compile(pdm_config::Configuration {}).image.size();
    CHECK(c.session.read_config() == c.unit.copy(0x1E20, 0x1E20 + length));
    c.unit.put(0x1E20 + length, std::array<uint8_t, 4> { 0xFF, 0xFF, 200, 0 });
    CHECK_EQ(c.session.read_config().size(), length + 200);
    c.unit.put(0x1E20 + length, std::array<uint8_t, 4> { 0xFF, 0xFF, 0xFE, 0x5F }); // longer than there is room
    CHECK_EQ(c.session.read_config().size(), length);
    for (size_t a = 0x1E20; a < 0x1E24; ++a)
    {
        c.unit.memory[a] = 0xFF;
    }
    CHECK_EQ(error_of([&] { (void)c.session.read_config(); }), "the PDM holds no configuration");
}
