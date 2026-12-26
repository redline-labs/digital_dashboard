// The board without a firmware image: small programs written here, the inputs by name, the agent methods, and dumps and
// parameters that make no sense.
#include <unistd.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent_control/dispatcher.h"
#include "blackbox/top/spec.h"
#include "common/files.h"
#include "host/hosted_board.h"
#include "mctest/test.h"

using namespace sim;
using json = nlohmann::json;

namespace {

// A directory with a dump, gone at the end.
struct Dump {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() / ("blackbox_test_board." + std::to_string(::getpid()));
    Dump() {
        std::filesystem::create_directories(path);
    }
    ~Dump() {
        std::filesystem::remove_all(path);
    }
    void put(const std::string& name, const std::vector<uint8_t>& bytes) const {
        std::ofstream out(path / name, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    }
};

std::string refusal(const blackbox::BlackboxOptions& options) {
    try {
        blackbox::make_blackbox(options);
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return {};
}

// main: CALLR sub; JMPR main -- sub: ADD R1, #1; NOP; RET
const std::vector<uint8_t> kProgram = {0xBB, 0x02, 0x0D, 0xFE, 0xCC, 0x00, 0x08, 0x11, 0xCC, 0x00, 0xCB, 0x00};

struct Served {
    Dump dump;
    std::unique_ptr<common::HostedBoard> board;
    agent_control::Dispatcher dispatcher{"blackbox_sim"};
    Served() {
        dump.put("flash_C00000.bin", kProgram);
        board = std::make_unique<common::HostedBoard>(
            blackbox::kSpec, common::BoardSettings{.values = {{"dump", dump.path.string()}}});
        board->register_methods(dispatcher, common::ServerHooks{});
    }
    blackbox::Blackbox& box() {
        return dynamic_cast<blackbox::BlackboxBoard&>(board->board()).blackbox();
    }
    json call(const std::string& method, const json& params = json::object()) {
        const json request{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return json::parse(dispatcher.handleLine(request.dump()));
    }
    std::string reason(const std::string& method, const json& params) {
        const json reply = call(method, params);
        return reply.contains("error") ? reply["error"]["data"].value("reason", "") : "";
    }
};

bool near(double a, double b, double tolerance) {
    return std::abs(a - b) <= tolerance;
}

}  // namespace

TEST(dumps_that_are_none) {
    Dump d;
    CHECK(refusal({.dump = d.path / "missing"}).find("missing") != std::string::npos);
    CHECK(refusal({.dump = d.path}).find("no flash_") != std::string::npos);
    d.put("flash_XYZ123.bin", {1, 2});
    d.put("flash_C0000.bin", {1, 2});
    CHECK(refusal({.dump = d.path}).find("no flash_") != std::string::npos);
    d.put("flash_000000.bin", {1, 2});
    CHECK(refusal({.dump = d.path}).find("flash_000000.bin") != std::string::npos);
    std::filesystem::remove(d.path / "flash_000000.bin");
    d.put("flash_C00000.bin", kProgram);
    CHECK_EQ(refusal({.dump = d.path}), "");
    d.put("eeprom.bin", std::vector<uint8_t>(100));
    CHECK(refusal({.dump = d.path, .eeprom = d.path / "eeprom.bin"}).find("512") != std::string::npos);
}

TEST(inputs_by_name) {
    Served s;
    const json rest = s.call("inputs")["result"];
    CHECK(near(rest["supply.v"], 12.0, 0.01));
    CHECK(near(rest["sensor_supply.v"], 5.0, 0.01));
    CHECK(near(rest["gate[1].position.v"], 0, 0));
    const json set = s.call("input.set", {{"input", "gate[1].position.v"}, {"value", 2.5}})["result"];
    CHECK(near(set["gate[1].position.v"], 2.5, 0.01));
    CHECK(near(set["gate[2].position.v"], 0, 0));
    CHECK_EQ(s.box().soc.adc->input(0), 2048);
    CHECK_EQ(s.reason("input.set", {{"input", "gate[3].position.v"}, {"value", 1}}), "BAD_PARAMS");
    CHECK_EQ(s.reason("input.set", {{"input", "supply.v"}, {"value", 100}}), "BAD_PARAMS");
    CHECK_EQ(s.reason("input.set", {{"input", "supply.v"}, {"value", -1}}), "BAD_PARAMS");
    CHECK_EQ(s.reason("input.set", {{"input", "supply.v"}, {"value", "twelve"}}), "BAD_PARAMS");
    CHECK_EQ(s.reason("input.set", {{"input", "supply.v"}}), "BAD_PARAMS");
    CHECK_EQ(s.reason("input.set", json::object()), "BAD_PARAMS");
}

TEST(a_pwm_input_toggles_its_pin) {
    Served s;
    CHECK_EQ(s.reason("input.set", {{"input", "gate[1].pwm.duty"}, {"value", 0.3}}), "BAD_PARAMS");  // no signal yet
    s.call("input.set", {{"input", "gate[1].pwm.hz"}, {"value", 1000}});
    s.call("input.set", {{"input", "gate[1].pwm.duty"}, {"value", 0.25}});
    CHECK_EQ(s.reason("input.set", {{"input", "gate[1].pwm.duty"}, {"value", 1.5}}), "BAD_PARAMS");
    // in the range, but no square wave
    CHECK_EQ(s.reason("input.set", {{"input", "gate[1].pwm.duty"}, {"value", 0}}), "BAD_PARAMS");
    CHECK_EQ(s.reason("input.set", {{"input", "gate[1].pwm.duty"}, {"value", 1}}), "BAD_PARAMS");
    CHECK_EQ(s.reason("input.set", {{"input", "gate[1].pwm.hz"}, {"value", 1e9}}), "BAD_PARAMS");
    blackbox::Blackbox& box = s.box();
    int high = 0;
    for (int k = 0; k < 1000; k++) {
        box.m().run_until(box.m().now() + 640);  // a hundredth of a period
        high += (box.soc.ports->pins(xc2300d::Port::P2) >> 8 & 1) != 0 ? 1 : 0;
        CHECK((box.soc.ports->pins(xc2300d::Port::P2) & 1u << 7) == 0);
    }
    CHECK(near(high, 250, 10));
}

TEST(a_snapshot_keeps_the_phase_of_a_pwm_input) {
    Served s;
    s.call("input.set", {{"input", "gate[1].pwm.hz"}, {"value", 1000}});
    s.call("input.set", {{"input", "gate[1].pwm.duty"}, {"value", 0.25}});
    blackbox::Blackbox& box = s.box();
    box.m().run_until(box.m().now() + 100'000);
    const auto snapshot = box.m().snapshot();
    const auto record = [&] {
        std::vector<bool> levels;
        for (int k = 0; k < 300; k++) {
            box.m().run_until(box.m().now() + 640);
            levels.push_back((box.soc.ports->pins(xc2300d::Port::P2) >> 8 & 1) != 0);
        }
        return levels;
    };
    const std::vector<bool> first = record();
    s.call("input.set", {{"input", "gate[1].pwm.hz"}, {"value", 0}});
    box.m().run_until(box.m().now() + 1000);
    box.m().restore(snapshot);
    CHECK(record() == first);
}

TEST(a_pin_of_the_chip_resets_it) {
    constexpr uint32_t kOut = 0xFFA6, kIocr = 0xE844, kOmr = 0xE9C8, kRam = 0xD000;  // of port 2, P2.2
    Served s;
    c166::Machine& m = s.box().m();
    const uint64_t before = m.reset_count();
    m.write16(kRam, 0x1234);
    m.write16(kOut, 0x0004);
    m.write16(kIocr, 0x00C0);  // open drain, and high
    m.run_until(m.now() + 100);
    CHECK_EQ(m.reset_count(), before);
    m.write16(kOmr, 0x0400);  // low
    m.run_until(m.now() + 100);
    CHECK_EQ(m.reset_count(), before + 1);
    CHECK_EQ(m.read16(kIocr), 0);       // so nothing holds it down,
    CHECK_EQ(m.read16(kRam), 0x1234);  // and the memory was never without power
}

TEST(the_debugger_sees_the_program) {
    Served s;
    blackbox::BlackboxTarget t(s.box(), common::Symbols{});
    CHECK_EQ(t.decode(0xC0'0000).text, "CALLR 0006h");
    CHECK(t.decode(0xC0'0000).call);
    CHECK(t.decode(0xC0'000A).ret);
    CHECK(!t.decode(0xC0'0001).valid);
    CHECK(!t.decode(0xFFFF'0000).valid);
    CHECK_EQ(t.pc(), 0xC0'0000u);
    CHECK(t.step_instruction(1000).kind == common::TargetStopKind::Time);
    CHECK(t.stepped());
    CHECK_EQ(t.pc(), 0xC0'0006u);
    const auto frames = t.return_addresses();
    CHECK(frames.size() == 1 && frames[0] == 0xC0'0002);
    CHECK(t.write_register("r7", 0x1234));
    CHECK_EQ(t.registers()["r7"], 0x1234);
    CHECK(!t.write_register("r16", 0));
    CHECK(!t.read_register("nothing"));
    CHECK(t.write_register("mdl", 5));
    const auto mdc = t.read_register("mdc");
    CHECK(t.read_register("mdl") == 5u && t.read_register("mdc") == mdc);  // reading MDL here is no read of the program's
    uint8_t byte = 0x5A;
    CHECK(t.poke(0xD000, &byte, 1));
    byte = 0;
    CHECK(t.peek(0xD000, &byte, 1) && byte == 0x5A);
    CHECK(!t.peek(0x100'0000, &byte, 1));
    const auto snapshot = t.snapshot();
    const uint64_t r1 = t.read_register("r1").value();
    t.run_until(t.now() + 1000);
    CHECK(t.read_register("r1") != r1);
    t.restore(snapshot);
    CHECK(t.read_register("r1") == r1);
}

TEST(a_profile_says_what_ran_and_of_which_firmware) {
    Served s;
    const std::string path = s.dump.path / "run.profile";
    CHECK_EQ(s.reason("profile.save", {{"path", path}}), "FAILED");  // nothing was recorded
    CHECK_EQ(s.call("profile.start")["result"]["recording"], true);
    s.board->run_until(0.001);
    CHECK_EQ(s.call("profile.stop")["result"]["recording"], false);
    const json saved = s.call("profile.save", {{"path", path}})["result"];
    CHECK_EQ(saved["instructions"], 5);
    const auto bytes = common::read_file(path);
    const common::Profile p = common::profile_from_text(std::string(bytes.begin(), bytes.end()));
    CHECK_EQ(p.board, "blackbox");
    CHECK_EQ(p.firmware, blackbox::firmware_hash(s.box().m().core()));
    CHECK(p.instructions.size() == 5 && p.instructions[0].at == 0xC0'0000 && p.instructions[0].count > 100);
    CHECK_EQ(s.reason("profile.save", {{"path", s.dump.path / "none" / "run"}}), "FAILED");
    s.call("profile.clear");
    CHECK_EQ(s.call("profile.status")["result"]["instructions"], 0);
}

TEST(parameters_that_make_no_sense) {
    Served s;
    CHECK_EQ(s.reason("can.send", {{"id", 0x2000'0000}, {"data", ""}}), "BAD_PARAMS");
    CHECK_EQ(s.reason("can.send", {{"id", 0x800}, {"extended", false}}), "BAD_PARAMS");
    CHECK_EQ(s.reason("can.send", {{"id", 1}, {"data", "001122334455667788"}}), "BAD_PARAMS");
    CHECK_EQ(s.reason("can.send", {{"id", 1}, {"data", "zz"}}), "BAD_PARAMS");
    CHECK_EQ(s.reason("serial.send", {{"data", ""}}), "BAD_PARAMS");
    CHECK_EQ(s.reason("serial.send", {{"data", "5"}}), "BAD_PARAMS");
    CHECK_EQ(s.call("serial", {{"since", 1000}})["result"]["next"], 0);
    // the controller is off the bus: a frame is missed, not kept
    s.call("can.send", {{"id", 1}, {"data", "00"}});
    s.board->run_until(0.01);
    CHECK_EQ(s.call("status")["result"]["can"]["missed"], 1);
    CHECK_EQ(s.call("status")["result"]["can"]["bit_rate"], 0);
}
