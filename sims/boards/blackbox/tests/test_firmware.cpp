// The box running the firmware read off a real one: what it puts on CAN, that it follows a target received there, its serial
// protocol and the EEPROM behind it -- the same, to the cycle, on every engine. The expected values are the maker's data sheet's and
// a bench unit's. Skips without BLACKBOX_DUMP.
#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "blackbox/top/served.h"
#include "mctest/test.h"

using namespace sim;
using common::CanFrame;

namespace {

const char* dump() {
    const char* const path = std::getenv("BLACKBOX_DUMP");
    return path != nullptr && *path != '\0' ? path : nullptr;
}

#define NEED_DUMP()                          \
    if (!dump()) {                           \
        mctest::skip("BLACKBOX_DUMP not set"); \
        return;                              \
    }

struct Bus final : common::CanNode {
    std::vector<std::pair<CanFrame, uint64_t>> got;
    bool receive(const CanFrame& f, const common::CanNode&, uint64_t now) override {
        got.emplace_back(f, now);
        return true;
    }
    size_t count(uint32_t id) const {
        return size_t(std::ranges::count_if(got, [id](const auto& g) { return g.first.id == id; }));
    }
    // A big-endian word of the last frame with this identifier.
    int word(uint32_t id, size_t at) const {
        for (auto it = got.rbegin(); it != got.rend(); ++it) {
            if (it->first.id == id) {
                return it->first.data[at] << 8 | it->first.data[at + 1];
            }
        }
        return -1;
    }
    int byte(uint32_t id, size_t at) const {
        const int w = word(id, at & ~size_t{1});
        return w < 0 ? w : (at & 1) != 0 ? w & 0xFF : w >> 8;
    }
};

struct Running {
    std::unique_ptr<blackbox::Blackbox> box;
    Bus bus;

    explicit Running(c166::Engine engine = c166::kDefaultEngine) {
        box = blackbox::make_blackbox({.dump = dump(), .engine = engine});
        box->can_bus.attach(bus);
    }
    void run(double seconds) {
        box->m().run_until(box->m().now() + uint64_t(seconds * double(blackbox::kClockHz)));
    }
    // A serial command with its checksum: the two bytes that make the sum of all the words' bytes 0.
    std::vector<uint8_t> command(std::vector<uint8_t> bytes, bool checksum = true) {
        if (checksum) {
            unsigned sum = 0;
            for (const uint8_t b : bytes) {
                sum += b;
            }
            bytes.push_back(uint8_t(0u - sum));
            bytes.push_back(uint8_t((0u - sum) >> 8));
        }
        box->take_serial();
        box->serial_send(bytes);
        run(0.2);
        return box->take_serial();
    }
    bool set(uint8_t id, uint16_t value) {
        const auto reply = command({0x57, 0x01, id, uint8_t(value), uint8_t(value >> 8)});
        return reply.size() == 5 && reply[2] == 0x05;
    }
    void analog(const char* name, double value) {
        box->set_analog(*blackbox::find_analog(name), value);
    }
    // The same frame at 100 Hz, as the data sheet has a master send it.
    void send(uint32_t id, const std::vector<uint8_t>& data, double seconds) {
        CanFrame f;
        f.id = id;
        f.len = uint8_t(data.size());
        std::ranges::copy(data, f.data.begin());
        for (int k = 0; k < int(seconds * 100); k++) {
            box->can_bus.send(bus, f, box->m().now());
            run(0.01);
        }
    }
};

bool checksum_holds(const std::vector<uint8_t>& reply, size_t sum_at) {
    unsigned sum = 0;
    for (size_t k = 0; k < sum_at; k++) {
        sum += reply[k];
    }
    return reply.size() >= sum_at + 2 && uint16_t(sum + reply[sum_at] + 256u * reply[sum_at + 1]) == 0;
}

}  // namespace

TEST(it_sends_its_seven_frames_a_hundred_times_a_second) {
    NEED_DUMP();
    Running r;
    r.run(1);
    CHECK_EQ(r.box->soc.can->bit_rate(0), 1'000'000u);
    for (uint32_t id = 0x100; id <= 0x106; id++) {
        CHECK(r.bus.count(id) >= 95 && r.bus.count(id) <= 100);
    }
    CHECK_EQ(r.bus.count(0x902), 1u);
    CHECK(std::abs(r.bus.word(0x106, 0) - 12000) < 20);  // the supply, mV
    CHECK(std::abs(r.bus.word(0x106, 2) - 5000) < 20);   // the sensor supply
    CHECK_EQ(r.box->m().reset_count(), 1u);
}

TEST(it_follows_a_target_received_on_can) {
    NEED_DUMP();
    Running r;
    for (const char* name : {"gate[1].position.v", "gate[2].position.v"}) {
        r.analog(name, 2.5);
    }
    for (const char* name : {"gate[1].enable.v", "gate[2].enable.v"}) {
        r.analog(name, 12);
    }
    for (const char* name : {"gate[1].temperature.v", "gate[2].temperature.v"}) {
        r.analog(name, 1.83);
    }
    r.run(1);
    // Straight 1:1 translation, CAN targets, 140 C shutdown, no auto stop, parking, preload or deadbands.
    for (const auto& [id, value] : std::initializer_list<std::pair<uint8_t, uint16_t>>{
             {100, 7}, {101, 7}, {102, 1}, {103, 1}, {104, 1}, {105, 1}, {106, 1400}, {107, 0x100}, {108, 0x110},
             {109, 0}, {110, 1}, {111, 1}, {115, 0}, {116, 0}, {117, 0}, {118, 0}, {119, 0}, {120, 0}, {121, 0}, {122, 0},
             {123, 0}, {124, 0}, {125, 0}}) {
        CHECK(r.set(id, value));
    }
    const uint64_t before = r.box->soc.can->frames_received(0);
    r.send(0x110, {0x01, 0xF4, 0x00, 0xC8, 0, 0, 0, 0}, 1);  // 50.0 % and 20.0 %
    CHECK_EQ(r.box->soc.can->frames_received(0) - before, 100u);
    CHECK_EQ(r.bus.word(0x100, 2), 500);   // gate 1's area target
    CHECK_EQ(r.bus.word(0x100, 6), 500);   // and its position target
    CHECK_EQ(r.bus.word(0x103, 2), 200);   // gate 2's
    CHECK_EQ(r.bus.byte(0x101, 7), 17);    // ON-Target CAN
    r.send(0x110, {0x00, 0x64, 0x02, 0x58, 0, 0, 0, 0}, 0.5);
    CHECK_EQ(r.bus.word(0x100, 2), 100);
    CHECK_EQ(r.bus.word(0x103, 2), 600);

    // an identifier it has no use for
    const uint64_t missed = r.box->soc.can->frames_missed(0);
    r.send(0x123, {1, 2, 3}, 0.1);
    CHECK_EQ(r.box->soc.can->frames_missed(0) - missed, 10u);
    CHECK_EQ(r.box->m().reset_count(), 1u);
}

TEST(it_answers_on_the_serial_port_and_keeps_settings) {
    NEED_DUMP();
    Running r;
    r.run(1);
    const auto ping = r.command({0x50, 0x01}, false);
    CHECK_EQ(ping.size(), 9u);
    CHECK(checksum_holds(ping, 7));
    CHECK_EQ(ping[3], 19);  // the firmware's version
    CHECK(r.set(106, 1234));
    CHECK(!r.set(5, 1));  // no such setting
    CHECK(r.box->eeprom_writes() > 0);
    const auto settings = r.command({0x52, 0x02, 0x01});
    CHECK_EQ(settings.size(), 38u);
    CHECK(checksum_holds(settings, 36));
    CHECK_EQ(settings[8] | settings[9] << 8, 1234);
    CHECK(r.command({0x52, 0x02, 0x01, 0x00, 0x00}, false).size() != 38);  // a wrong checksum

    const auto runtimes = r.command({0x52, 0x01, 0x72});
    CHECK_EQ(runtimes.size(), 96u);
    CHECK(checksum_holds(runtimes, 92));

    // what it kept is there after a power cycle
    r.box->power_on();
    r.run(1);
    const auto again = r.command({0x52, 0x02, 0x01});
    CHECK(again.size() == 38 && (again[8] | again[9] << 8) == 1234);
}

TEST(a_factory_write_starts_it_again_on_defaults) {
    NEED_DUMP();
    Running r;
    r.run(1);
    CHECK(r.set(106, 1234));
    CHECK_EQ(r.box->m().reset_count(), 1u);
    r.command({0x57, 0x46, 0x0A, 0xD2, 0x04, 0x12, 0x02});  // serial number 1234, hardware 18, two gates
    r.run(1);
    CHECK_EQ(r.box->m().reset_count(), 2u);
    const auto settings = r.command({0x52, 0x02, 0x01});
    CHECK_EQ(settings.size(), 38u);
    CHECK(checksum_holds(settings, 36));
    CHECK_EQ(settings[6] | settings[7] << 8, 1234);
    CHECK_EQ(settings[8] | settings[9] << 8, 1400);
}

TEST(every_engine_does_the_same) {
    NEED_DUMP();
    std::vector<std::pair<CanFrame, uint64_t>> first;
    c166::CpuState state;
    for (const c166::Engine engine : {c166::Engine::Interpreter, c166::Engine::Block, c166::Engine::Jit}) {
        Running r(engine);
        r.run(0.7);
        r.send(0x110, {0x01, 0xF4, 0, 0, 0, 0, 0, 0}, 0.1);
        r.command({0x52, 0x01, 0x72});
        if (first.empty()) {
            first = r.bus.got;
            state = r.box->m().cpu();
            CHECK(!first.empty());
            continue;
        }
        CHECK(r.box->m().cpu() == state);
        CHECK_EQ(r.bus.got.size(), first.size());
        for (size_t k = 0; k < std::min(first.size(), r.bus.got.size()); k++) {
            const auto& [a, at] = first[k];
            const auto& [b, bt] = r.bus.got[k];
            if (a.id != b.id || a.data != b.data || at != bt) {
                CHECK(false);
                break;
            }
        }
    }
}

TEST(a_snapshot_runs_on_as_the_original) {
    NEED_DUMP();
    Running r;
    r.run(0.5);
    const auto snapshot = r.box->m().snapshot();
    r.bus.got.clear();
    r.run(0.2);
    const auto original = r.bus.got;
    r.box->m().restore(snapshot);
    r.bus.got.clear();
    r.run(0.2);
    CHECK_EQ(r.bus.got.size(), original.size());
    for (size_t k = 0; k < std::min(original.size(), r.bus.got.size()); k++) {
        CHECK_EQ(r.bus.got[k].second, original[k].second);
    }
}
