// The keypad running the firmware read off a real 15-key one, over CAN as its EDS describes it: it boots, sends its
// heartbeats, answers SDO, reports each key at its own bit and lights the indicator it is told to -- and does all of it
// the same, to the cycle, on every engine. Skips without GRAYHILL3K_FLASH and GRAYHILL3K_EEPROM.
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent_control/dispatcher.h"
#include "grayhill3k/top/served.h"
#include "mctest/test.h"

using namespace sim;
using json = nlohmann::json;
using common::CanFrame;

namespace {

const char* image(const char* name) {
    const char* const path = std::getenv(name);
    return path != nullptr && *path != '\0' ? path : nullptr;
}

#define NEED_IMAGES()                                                                \
    if (!image("GRAYHILL3K_FLASH") || !image("GRAYHILL3K_EEPROM")) {                 \
        mctest::skip("GRAYHILL3K_FLASH or GRAYHILL3K_EEPROM not set");               \
        return;                                                                      \
    }

CanFrame frame(uint32_t id, std::initializer_list<uint8_t> data) {
    CanFrame f;
    f.id = id;
    f.len = uint8_t(data.size());
    std::copy(data.begin(), data.end(), f.data.begin());
    return f;
}

struct Bus final : common::CanNode {
    std::vector<std::pair<CanFrame, uint64_t>> got;
    bool receive(const CanFrame& f, const common::CanNode&, uint64_t now) override {
        got.emplace_back(f, now);
        return true;
    }
    // The last frame with this identifier, if there is one.
    const CanFrame* last(uint32_t id) const {
        for (auto it = got.rbegin(); it != got.rend(); ++it) {
            if (it->first.id == id) {
                return &it->first;
            }
        }
        return nullptr;
    }
};

struct Running {
    std::unique_ptr<grayhill3k::Keypad> keypad;
    Bus bus;
    uint32_t node = 0;

    explicit Running(avr::Engine engine = avr::kDefaultEngine) {
        grayhill3k::KeypadOptions options;
        options.flash = image("GRAYHILL3K_FLASH");
        options.eeprom = image("GRAYHILL3K_EEPROM");
        options.engine = engine;
        keypad = grayhill3k::make_keypad(options);
        keypad->can_bus.attach(bus);
        run_ms(200);
        // the boot-up message says who it is
        for (const auto& [f, t] : bus.got) {
            if (f.id > 0x700 && f.id < 0x780 && f.len == 1 && f.data[0] == 0) {
                node = f.id - 0x700;
            }
        }
    }
    void run_ms(uint64_t ms) {
        const avr::Stop stop = keypad->m().run_until(keypad->m().now() + ms * (grayhill3k::kClockHz / 1000));
        CHECK(stop.kind == avr::StopKind::Limit);
    }
    void send(const CanFrame& f) {
        keypad->can_bus.send(bus, f, keypad->m().now());
    }
    void start() {
        send(frame(0x000, {0x01, uint8_t(node)}));
        run_ms(50);
    }
};

}  // namespace

TEST(keypad_boots_and_answers_sdo) {
    NEED_IMAGES();
    Running k;
    CHECK(k.node != 0);
    k.send(frame(0x600 + k.node, {0x40, 0x00, 0x10, 0x00, 0, 0, 0, 0}));
    k.run_ms(20);
    const CanFrame* const reply = k.bus.last(0x580 + k.node);
    CHECK(reply != nullptr);
    if (reply != nullptr) {
        CHECK_EQ(reply->data[0], 0x43);  // four bytes, expedited
        CHECK_EQ(reply->data[4] | (reply->data[5] << 8), 401);  // DS401: a generic I/O device
    }
    // an object that is not there: an abort
    k.send(frame(0x600 + k.node, {0x40, 0xFF, 0x3F, 0x00, 0, 0, 0, 0}));
    k.run_ms(20);
    CHECK_EQ(k.bus.last(0x580 + k.node)->data[0], 0x80);
    CHECK_EQ(k.keypad->soc.system->watchdog_resets(), 0u);
}

TEST(keypad_reports_every_key_at_its_bit) {
    NEED_IMAGES();
    Running k;
    k.start();
    for (size_t key = 0; key < k.keypad->panel->wiring().keys; key++) {
        k.keypad->panel->set_key(key, true);
        k.run_ms(100);
        const CanFrame* f = k.bus.last(0x180 + k.node);
        CHECK(f != nullptr && f->len == 3);
        if (f == nullptr) {
            return;
        }
        CHECK_EQ(f->data[0] | (f->data[1] << 8) | (f->data[2] << 16), 1 << key);
        k.keypad->panel->set_key(key, false);
        k.run_ms(100);
        f = k.bus.last(0x180 + k.node);
        CHECK_EQ(f->data[0] | f->data[1] | f->data[2], 0);
    }
}

TEST(keypad_lights_the_indicator_it_is_told_to) {
    NEED_IMAGES();
    Running k;
    k.start();
    const size_t keys = k.keypad->panel->wiring().keys;
    for (size_t bit = 0; bit < keys * grayhill3k::kIndicatorsPerKey; bit++) {
        CanFrame f = frame(0x200 + k.node, {0, 0, 0, 0, 0, 0, 0, 0});
        f.data[bit / 8] = uint8_t(1u << (bit % 8));
        k.send(f);
        k.run_ms(50);
        for (size_t other = 0; other < keys * grayhill3k::kIndicatorsPerKey; other++) {
            const bool lit =
                k.keypad->panel->lit(other / grayhill3k::kIndicatorsPerKey, other % grayhill3k::kIndicatorsPerKey);
            if (lit != (other == bit)) {
                std::fprintf(stderr, "bit %zu: indicator %zu is %s\n", bit, other, lit ? "lit" : "dark");
                CHECK(false);
            }
        }
    }
}

TEST(keypad_dims_what_it_is_told_to) {
    NEED_IMAGES();
    Running k;
    k.start();
    // object 0x6411: two 16-bit values, the indicators' and the backlight's
    k.send(frame(0x300 + k.node, {0xFF, 0x00, 0x00, 0x00}));
    k.run_ms(20);
    const double full = k.keypad->panel->indicator_brightness();
    CHECK_EQ(k.keypad->panel->backlight(), 0.0);
    k.send(frame(0x300 + k.node, {0x20, 0x00, 0xFF, 0x00}));
    k.run_ms(20);
    CHECK(full > 0.95);
    CHECK(k.keypad->panel->indicator_brightness() < full);
    CHECK(k.keypad->panel->indicator_brightness() > 0.0);
    CHECK(k.keypad->panel->backlight() > 0.95);
}

TEST(keypad_every_engine_does_the_same_to_the_cycle) {
    NEED_IMAGES();
    std::vector<std::unique_ptr<Running>> all;
    for (const avr::Engine engine : {avr::Engine::Interpreter, avr::Engine::Block, avr::kDefaultEngine}) {
        all.push_back(std::make_unique<Running>(engine));
    }
    // time cut where nothing in the firmware is: whatever an engine does ahead of time shows
    for (int round = 0; round < 1500; round++) {
        const uint64_t slice = 997 + uint64_t(round) * 7 % 4001;
        for (const auto& k : all) {
            if (round == 100) {
                k->send(frame(0x000, {0x01, 0x00}));
            }
            if (round % 50 == 10) {
                k->keypad->panel->set_key(size_t(round / 50) % 15, round % 100 == 10);
            }
            if (round % 37 == 0) {
                k->send(frame(0x200 + k->node, {uint8_t(round), uint8_t(round >> 3), 0x55, 0, 0x12, 0}));
            }
            if (round % 90 == 5) {
                k->send(frame(0x600 + k->node, {0x40, 0x08, 0x10, 0, 0, 0, 0, 0}));
            }
            k->keypad->m().run_until(k->keypad->m().now() + slice);
        }
        const avr::CpuState& reference = all[0]->keypad->m().cpu();
        for (const auto& k : all) {
            const avr::CpuState& s = k->keypad->m().cpu();
            if (s.cycles != reference.cycles || s.pc != reference.pc || s.data != reference.data) {
                std::fprintf(stderr, "slice %d: cycle %llu, pc 0x%04X against 0x%04X\n", round,
                             static_cast<unsigned long long>(reference.cycles), s.pc, reference.pc);
                CHECK(false);
                return;
            }
        }
    }
    CHECK(all[0]->bus.got.size() > 20);
    for (const auto& k : all) {
        CHECK_EQ(k->bus.got.size(), all[0]->bus.got.size());
        for (size_t n = 0; n < std::min(k->bus.got.size(), all[0]->bus.got.size()); n++) {
            CHECK(k->bus.got[n].second == all[0]->bus.got[n].second);
        }
    }
}

TEST(keypad_without_an_eeprom_stays_quiet_or_boots_but_never_faults) {
    NEED_IMAGES();
    grayhill3k::KeypadOptions options;
    options.flash = image("GRAYHILL3K_FLASH");
    const auto keypad = grayhill3k::make_keypad(options);
    CHECK(keypad->m().run_until(5 * grayhill3k::kClockHz).kind == avr::StopKind::Limit);
}

TEST(keypad_through_the_agent_methods) {
    NEED_IMAGES();
    grayhill3k::KeypadOptions options;
    options.flash = image("GRAYHILL3K_FLASH");
    options.eeprom = image("GRAYHILL3K_EEPROM");
    grayhill3k::KeypadServed device(options);
    agent_control::Dispatcher dispatcher("grayhill3k_sim");
    device.register_methods(dispatcher, common::ServerHooks{});
    const auto call = [&](const std::string& method, const json& params = json::object()) {
        const json reply = json::parse(dispatcher.handleLine(
            json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}}.dump()));
        CHECK(!reply.contains("error"));
        return reply.value("result", json());
    };
    call("run", {{"seconds", 0.3}});
    const json status = call("status");
    CHECK(status["can"]["bit_rate"].get<int>() > 0);
    call("can.send", {{"id", 0}, {"data", "0100"}});
    call("run", {{"seconds", 0.1}});
    call("key.press", {{"key", 3}, {"seconds", 0.2}});
    call("run", {{"seconds", 0.1}});
    CHECK(call("keys")["pressed"] == json::array({3}));
    const json before = call("snapshot", {{"name", "pressed"}});
    call("run", {{"seconds", 0.3}});
    CHECK(call("keys")["pressed"].empty());

    // two reports: pressed, let go
    size_t reports = 0;
    const json received = call("can.recv");
    for (const json& f : received["frames"]) {
        const auto id = f["id"].get<uint32_t>();
        reports += f["from_keypad"].get<bool>() && id > 0x180 && id < 0x200 ? 1u : 0u;
    }
    CHECK(reports >= 2);

    // time goes back, and the key is down again
    call("restore", {{"name", "pressed"}});
    CHECK(call("keys")["pressed"] == json::array({3}));
    const double t = call("status")["t"].get<double>();
    call("step");
    CHECK(call("status")["t"].get<double>() > t);
    call("run", {{"seconds", 0.3}});
    CHECK(call("keys")["pressed"].empty());
}
