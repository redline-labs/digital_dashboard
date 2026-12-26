// The board without its firmware: every variant's keys and indicators, driven as a program would drive the pins, the
// brightnesses, and what the agent methods and the images say to nonsense.
#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent_control/dispatcher.h"
#include "atmega32c1/registers.h"
#include "avr/assembler.h"
#include "grayhill3k/top/spec.h"
#include "host/hosted_board.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::grayhill3k;
namespace reg = sim::atmega32c1::reg;
using json = nlohmann::json;

namespace {

// `rjmp .` where reset goes
std::vector<uint8_t> idle_image() {
    avr::Assembler a;
    a.org(0x3800);
    const auto loop = a.here();
    a.to(avr::Op::Rjmp, loop);
    return a.image();
}

constexpr uint16_t port_register(Port port) {
    return uint16_t(reg::PORTB + 3 * uint16_t(port));
}

struct Bench {
    Keypad k;
    explicit Bench(const Wiring& wiring) : k({.wiring = &wiring}) {
        k.load_flash(idle_image());
        k.power_on();
        for (const Pin pin : {kIndicatorData, kIndicatorClock, kIndicatorRows[0], kIndicatorRows[1], kIndicatorRows[2]}) {
            const auto ddr = uint16_t(port_register(pin.port) - 1);
            set(pin, true);
            k.m().write(ddr, uint8_t(k.m().read(ddr) | (1u << pin.bit)));
        }
    }
    void set(Pin pin, bool high) {
        const uint16_t port = port_register(pin.port);
        const uint8_t old = k.m().read(port);
        k.m().write(port, uint8_t(high ? old | (1u << pin.bit) : old & ~(1u << pin.bit)));
    }
    bool get(Pin pin) {
        return ((k.m().read(uint16_t(port_register(pin.port) - 2)) >> pin.bit) & 1) != 0;
    }
    void clock(bool data) {
        set(kIndicatorData, data);
        set(kIndicatorClock, false);
        set(kIndicatorClock, true);
    }
    void run_ms(uint64_t ms) {
        k.m().run_until(k.m().now() + ms * kClockHz / 1000);
    }
    // One row's refresh: position `lit` low.
    void row(size_t which, size_t lit) {
        for (const Pin pin : kIndicatorRows) {
            set(pin, true);
        }
        for (size_t p = k.panel->wiring().positions; p-- > 0;) {
            clock(p != lit);
        }
        clock(true);
        set(kIndicatorRows[which], false);
        run_ms(1);
    }
};

// A file that goes away again.
struct TempFile {
    std::string path;
    TempFile(const std::string& name, const std::string& contents)
        : path((std::filesystem::temp_directory_path() / (std::to_string(::getpid()) + "_" + name)).string()) {
        std::ofstream(path, std::ios::binary) << contents;
    }
    ~TempFile() {
        std::filesystem::remove(path);
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
};

}  // namespace

TEST(board_keys_pull_their_inputs_low) {
    for (const Wiring& wiring : kVariants) {
        Bench b(wiring);
        for (size_t input = 0; input < wiring.direct_inputs; input++) {
            b.set(kKeyInputs[input], true);  // the pull-up
        }
        for (size_t key = 0; key < wiring.keys; key++) {
            b.k.panel->set_key(key, true);
            size_t low = 0;
            for (size_t input = 0; input < wiring.direct_inputs; input++) {
                if (!b.get(kKeyInputs[input])) {
                    low++;
                    CHECK_EQ(wiring.key_of_input[input], key);
                }
            }
            CHECK_EQ(low, wiring.key_register && key >= wiring.direct_inputs ? 0u : 1u);
            b.k.panel->set_key(key, false);
        }
    }
}

TEST(board_twenty_keys_read_the_last_eight_through_the_register) {
    const Wiring& wiring = *find_variant("20");
    const KeyRegister r = *wiring.key_register;
    Bench b(wiring);
    b.k.m().write(reg::DDRD, uint8_t(b.k.m().read(reg::DDRD) | (1u << r.shift.bit) | (1u << r.clock.bit)));
    const auto scan = [&] {
        b.set(r.clock, false);
        b.set(r.shift, false);
        b.set(r.shift, true);
        uint32_t pressed = 0;
        for (size_t n = 0; n < r.inputs; n++) {
            pressed |= (b.get(r.data) ? 0u : 1u) << (r.first_input + r.inputs - 1 - n);
            b.set(r.clock, true);
            b.set(r.clock, false);
        }
        return pressed;
    };
    CHECK_EQ(scan(), 0u);
    for (size_t key = r.first_input; key < wiring.keys; key++) {
        b.k.panel->set_key(key, true);
        CHECK_EQ(scan(), 1u << key);
        b.k.panel->set_key(key, false);
    }
    // what is pressed after the load is not seen until the next
    b.set(r.shift, false);
    b.set(r.shift, true);
    b.k.panel->set_key(19, true);
    CHECK(b.get(r.data));
}

TEST(board_indicators_follow_the_shift_register_and_the_row) {
    for (const Wiring& wiring : kVariants) {
        Bench b(wiring);
        for (size_t which = 0; which < kIndicatorsPerKey; which++) {
            for (size_t key = 0; key < wiring.keys; key++) {
                b.row(which, wiring.position(key, which));
                for (size_t other = 0; other < wiring.keys; other++) {
                    CHECK_EQ(b.k.panel->lit(other, which), other == key);
                }
            }
        }
    }
}

TEST(board_crossed_indicators_are_the_first_only) {
    const Wiring& wiring = *find_variant("8b");
    CHECK_EQ(wiring.position(3, 0), 6u);
    CHECK_EQ(wiring.position(6, 0), 3u);
    CHECK_EQ(wiring.position(3, 1), 3u);
    CHECK_EQ(wiring.position(6, 2), 6u);
}

TEST(board_indicators_go_dark_when_nobody_refreshes_them) {
    Bench b(*find_variant("15"));
    b.row(1, 4);
    b.set(kIndicatorRows[1], true);
    CHECK(b.k.panel->lit(4, 1));  // for an eye
    CHECK(!b.k.panel->lit(4, 0));
    b.run_ms(30);
    CHECK(!b.k.panel->lit(4, 1));
}

TEST(board_snapshot_keeps_what_the_eye_still_sees) {
    Bench b(*find_variant("15"));
    b.row(1, 4);
    b.set(kIndicatorRows[1], true);
    b.run_ms(5);
    const auto snapshot = b.k.m().snapshot();
    b.run_ms(30);
    CHECK(!b.k.panel->lit(4, 1));
    b.row(1, 2);
    b.set(kIndicatorRows[1], true);
    b.k.m().restore(snapshot);
    CHECK(b.k.panel->lit(4, 1));
    CHECK(!b.k.panel->lit(2, 1));
    b.run_ms(30);
    CHECK(!b.k.panel->lit(4, 1));
}

TEST(board_brightness_from_the_pwm_or_the_pin) {
    Bench b(*find_variant("15"));
    CHECK_EQ(b.k.panel->indicator_brightness(), 0.0);
    CHECK_EQ(b.k.panel->backlight(), 0.0);
    b.k.m().write(reg::DDRC, 0x02);
    b.set(kBacklightPwm, true);
    CHECK_EQ(b.k.panel->backlight(), 1.0);
    b.k.m().write(reg::OCR1AH, 0);
    b.k.m().write(reg::OCR1AL, 51);
    b.k.m().write(reg::OCR1BH, 0);
    b.k.m().write(reg::OCR1BL, 102);
    b.k.m().write(reg::TCCR1A, 0xE1);
    b.k.m().write(reg::TCCR1B, 0x01);
    CHECK(std::abs(b.k.panel->indicator_brightness() - 0.2) < 1e-9);
    CHECK(std::abs(b.k.panel->backlight() - 0.4) < 1e-9);
}

TEST(board_keys_and_variants_that_are_not_there) {
    Bench b(*find_variant("8"));
    int refused = 0;
    for (const auto& what : {+[](Panel& p) { p.set_key(8, true); }, +[](Panel& p) { (void)p.lit(8, 0); },
                             +[](Panel& p) { (void)p.lit(0, 3); }}) {
        try {
            what(*b.k.panel);
        } catch (const std::out_of_range&) {
            refused++;
        }
    }
    CHECK_EQ(refused, 3);
    CHECK(find_variant("16") == nullptr);
    CHECK(find_variant("") == nullptr);
}

TEST(board_images_that_are_none) {
    const auto image = idle_image();
    const TempFile good("flash.bin", std::string(image.begin(), image.end()));
    const TempFile empty("empty.bin", "");
    const TempFile hex("flash.hex", ":100000000C94\n");
    const TempFile large("large.bin", std::string(40'000, '\0'));
    const auto error = [](const std::string& flash, const std::string& eeprom, const std::string& variant) {
        try {
            KeypadOptions options;
            options.flash = flash;
            options.eeprom = eeprom;
            options.variant = variant;
            make_keypad(options);
        } catch (const std::exception& e) {
            return std::string(e.what());
        }
        return std::string();
    };
    CHECK(error(good.path, "", "15").empty());
    CHECK(!error(good.path, "", "16").empty());
    CHECK(!error("/nonexistent/flash.bin", "", "15").empty());
    CHECK(!error(good.path, large.path, "15").empty());
    for (const TempFile* f : {&empty, &hex, &large}) {
        CHECK(error(f->path, "", "15").find(f->path) != std::string::npos);
    }
}

TEST(board_agent_methods) {
    const auto image = idle_image();
    const TempFile flash("methods.bin", std::string(image.begin(), image.end()));
    common::HostedBoard device(kSpec, {.values = {{"flash", flash.path}, {"variant", "12"}}});
    Keypad& keypad = dynamic_cast<KeypadBoard&>(device.board()).keypad();
    agent_control::Dispatcher dispatcher("grayhill3k_sim");
    device.register_methods(dispatcher, common::ServerHooks{});
    const auto call = [&](const std::string& method, const json& params) {
        return json::parse(dispatcher.handleLine(
            json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}}.dump()));
    };
    CHECK_EQ(call("status", json::object())["result"]["variant"].get<std::string>(), std::string("12"));
    common::HostedBoard unnamed(kSpec, {.values = {{"flash", flash.path}}});
    CHECK_EQ(dynamic_cast<KeypadBoard&>(unnamed.board()).keypad().panel->wiring().keys, 15u);
    CHECK_EQ(call("keys", json::object())["result"]["keys"].get<int>(), 12);
    CHECK(call("key.set", {{"key", 12}, {"pressed", true}})["result"]["pressed"] == json::array({12}));
    CHECK_EQ(call("leds", json::object())["result"]["indicators"].size(), 12u);

    const auto refused = [&](const std::string& method, const json& params) {
        const json reply = call(method, params);
        return reply.contains("error") && reply["error"]["data"]["reason"] == "BAD_PARAMS";
    };
    CHECK(refused("key.set", {{"key", 0}, {"pressed", true}}));
    CHECK(refused("key.set", {{"key", 13}, {"pressed", true}}));
    CHECK(refused("key.set", {{"key", 1}}));
    CHECK(refused("key.set", {{"key", 1}, {"pressed", "yes"}}));
    CHECK(refused("key.press", {{"key", 1}, {"seconds", -1}}));
    CHECK(refused("key.press", json::object()));
    CHECK(refused("can.send", {{"id", 0x800}, {"extended", false}, {"data", ""}}));
    CHECK(refused("can.send", {{"id", 0x1'0000'0001ull}, {"data", ""}}));
    CHECK(refused("can.send", {{"id", 1}, {"data", "001122334455667788"}}));
    CHECK(refused("can.send", {{"id", 1}, {"data", "0"}}));

    // names, through the shared debugger
    CHECK_EQ(call("read", {{"names", {"key[12]"}}})["result"].dump().find("error"), std::string::npos);
    std::string error;
    KeypadTarget target(keypad, {});
    CHECK_EQ(target.read_device_name("key[12]", error).value_or(-1), 1.0);
    CHECK_EQ(target.read_device_name("led[12].3", error).value_or(-1), 0.0);
    CHECK_EQ(target.read_device_name("TCNT1", error).value_or(-1), 0.0);
    CHECK(!target.read_device_name("nothing", error) && error.empty());
    for (const char* name : {"key[0]", "key[13]", "led[1]", "led[1].4", "led[13].1", "led[1].12"}) {
        CHECK(!target.read_device_name(name, error));
        CHECK(call("read", {{"names", {name}}})["result"].dump().find("error") != std::string::npos);
    }
    CHECK_EQ(target.write_device_name("key[12]", 0).value_or("?"), std::string());
    CHECK(!keypad.panel->key(11));
    CHECK(!target.write_device_name("key[12]", "down").value_or("").empty());
    CHECK(!target.write_device_name("key[12]", 2).value_or("").empty());
    CHECK(!target.write_device_name("key[13]", 1));
    CHECK_EQ(target.write_device_name("led[1].1", 1).value_or("?"), std::string("led[1].1: can only be read"));
    // a board of 12 keys lists 12, though the table has 20
    CHECK_EQ(call("io", json::object())["result"].size(), 12u + 36u + 6u);
    CHECK(!target.write_device_name("key[", 1));

    // memory: the flash reads by byte, the data space and the EEPROM at their places, nothing in between
    uint8_t bytes[2] = {};
    CHECK(target.peek(0x7000, bytes, 2) && bytes[0] == 0xFF && bytes[1] == 0xCF);
    CHECK(target.decode(0x7000).text.find("rjmp") != std::string::npos);
    CHECK(!target.decode(0x7001).valid);
    CHECK(!target.decode(0x8000).valid);
    CHECK(!target.peek(0x7FFF, bytes, 2));
    CHECK(!target.peek(avr::kDataBase + 0x8FF, bytes, 2));
    CHECK(target.peek(avr::kEepromBase + 0x3FF, bytes, 1) && bytes[0] == 0xFF);
    CHECK(!target.peek(avr::kEepromBase + 0x400, bytes, 1) && !target.poke(avr::kEepromBase + 0x400, bytes, 1));
    bytes[0] = 0x5A;
    CHECK(target.poke(avr::kEepromBase + 0x3FF, bytes, 1) && target.peek(avr::kEepromBase + 0x3FF, bytes + 1, 1));
    CHECK_EQ(bytes[1], 0x5A);
    // a register of two bytes reads as one value
    keypad.m().poke(atmega32c1::reg::EEARL, 0x34);
    keypad.m().poke(atmega32c1::reg::EEARL + 1, 0x01);
    CHECK_EQ(target.read_device_name("EEAR", error).value_or(-1), double(0x0134));
    CHECK(!target.poke(0, bytes, 1));
}
