// The PDM32 as the host takes it (top/spec.h), on a program of four instructions: its options, the connector set and
// read by name and through its methods, loads and inputs given as text, and whose frames the data stream is made of.
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "agent_control/dispatcher.h"
#include "host/hosted_board.h"
#include "mctest/test.h"
#include "pdm32/top/spec.h"

using namespace sim;
using json = nlohmann::json;

namespace {

struct TextFile {
    std::string path;
    TextFile(const std::string& name, const std::string& text)
        : path((std::filesystem::temp_directory_path() / (std::to_string(::getpid()) + "_pdm32_" + name)).string()) {
        std::ofstream(path) << text;
    }
    ~TextFile() {
        std::filesystem::remove(path);
    }
    TextFile(const TextFile&) = delete;
    TextFile& operator=(const TextFile&) = delete;
};

// loop: INC $80; CLRA; STA $FFFF (the watchdog); BRA loop -- where the boot ROM starts the application
constexpr const char* kProgram = "S10B80063C804FC7FFFF20F886\nS9030000FC\n";

struct Served {
    TextFile firmware{"firmware.hex", kProgram};
    common::HostedBoard board;
    agent_control::Dispatcher dispatcher{"pdm32_sim"};

    explicit Served(std::map<std::string, std::string> more = {}) : board(pdm32::kSpec, settings(std::move(more))) {
        board.register_methods(dispatcher, common::ServerHooks{});
    }
    common::BoardSettings settings(std::map<std::string, std::string> values) const {
        values["firmware"] = firmware.path;
        return {.values = std::move(values)};
    }
    pdm32::Instance& pdm() {
        return dynamic_cast<pdm32::Pdm32Simulated&>(board.board()).instance();
    }
    json call(const std::string& method, const json& params = json::object()) {
        const json request{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
        return json::parse(dispatcher.handleLine(request.dump()));
    }
    bool refused(const std::string& method, const json& params) {
        const json reply = call(method, params);
        return reply.contains("error") && reply["error"]["data"]["reason"] == "BAD_PARAMS";
    }
    json read(const std::string& name) {
        const json reply = call("read", {{"names", {name}}})["result"];
        // "errors" is there only when something failed, and [] on a const json without the key is undefined.
        return reply.contains("errors") ? json("error") : reply["values"][name];
    }
};

std::string refusal(std::map<std::string, std::string> values) {
    try {
        common::HostedBoard board(pdm32::kSpec, {.values = std::move(values)});
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

}  // namespace

TEST(pdm32_spec_what_does_not_make_one) {
    const TextFile firmware("good.hex", kProgram);
    const TextFile garbage("garbage.hex", "S10B80063C80\n");
    const TextFile scenario("scenario.json", R"({"loads": [{"output": 33, "load": "6"}]})");
    CHECK(refusal({}).starts_with("no firmware"));
    CHECK(!refusal({{"firmware", garbage.path}}).empty());
    CHECK(!refusal({{"firmware", "/nonexistent.hex"}}).empty());
    CHECK(!refusal({{"firmware", firmware.path}, {"scenario", "/nonexistent.json"}}).empty());
    CHECK(refusal({{"firmware", firmware.path}, {"scenario", scenario.path}}).find("output 33") != std::string::npos);
    CHECK(refusal({{"firmware", firmware.path}, {"engine", "steam"}}).starts_with("engine"));
}

TEST(pdm32_spec_the_engine_asked_for_wins_over_the_scenarios) {
    const TextFile scenario("engine.json", R"({"engine": "interp"})");
    CHECK(Served({{"scenario", scenario.path}}).pdm().m().cfg.engine == common::Engine::Interpreter);
    CHECK(Served({{"scenario", scenario.path}, {"engine", "block"}}).pdm().m().cfg.engine == common::Engine::Block);
    CHECK(Served().pdm().m().cfg.engine == hc08::kDefaultCpuEngine);
}

TEST(pdm32_spec_runs_the_program) {
    Served s;
    s.call("run", {{"seconds", 0.01}});
    CHECK(s.read("$80").get<double>() > 0);
    const json status = s.call("status")["result"];
    CHECK(status["cpu_mode"] == "run" && status["resets"] == 1 && status["can_frames_sent"] == 0);
}

TEST(pdm32_spec_loads_and_inputs_as_numbers_and_text) {
    Served s;
    const auto set = [&](const std::string& name, const json& value) {
        return s.call("set", {{"name", name}, {"value", value}}).contains("result");
    };
    CHECK(set("out[1].load", 6) && s.read("out[1].load") == 6.0);
    CHECK(set("out[1].load", "4.5") && s.read("out[1].load") == 4.5);
    CHECK(set("out[1].load", "short") && s.read("out[1].load") < 0.1);
    CHECK(set("out[32].load", "lamp:3") && s.read("out[32].load") < 3.0);
    CHECK(set("out[1].load", "open"));
    CHECK_EQ(s.call("outputs")["result"][0]["load"], json("open"));
    CHECK(set("in[23].v", 5) && s.read("in[23].v") == 5.0);
    CHECK(set("in[23].v", "7.5") && s.read("in[23].v") == 7.5);
    CHECK(set("battery", "12.5") && s.read("battery") == 12.5);
    CHECK(set("in[23].v", "open") && s.read("in[23].v") == 12.5);  // its pull-up's

    CHECK(!set("out[1].load", -1) && !set("out[1].load", "-1") && !set("out[1].load", "zz") && !set("out[1].load", 1e9));
    CHECK(!set("out[0].load", 1) && !set("out[33].load", "short") && !set("out[1].v", 1));
    CHECK(!set("in[0].v", 1) && !set("in[24].v", "open") && !set("in[1].v", "x") && !set("in[1].v", -1));
    CHECK(s.call("set", {{"name", "in[1].v"}, {"value", "x"}}).dump().find("volts, or") != std::string::npos);
    CHECK(!set("in[1].v", json::array()) && !set("battery", "x") && !set("battery", 41) && !set("battery", "nan"));
    CHECK(s.read("battery") == 12.5 && s.read("out[33].v") == "error" && s.read("in[24].raw") == "error");
}

TEST(pdm32_spec_connector_methods) {
    Served s;
    CHECK(s.call("load.set", {{"output", 2}, {"load", "short"}})["result"]["ok"] == true);
    CHECK(s.call("input.set", {{"input", 1}, {"volts", 3}})["result"]["ok"] == true);
    CHECK(s.call("battery.set", {{"volts", 11}})["result"]["ok"] == true);
    const json pins = s.call("pins")["result"];
    CHECK(pins["battery_v"] == 11.0 && pins["inputs"][0]["v"] == 3.0 && pins["outputs"].size() == 32);
    CHECK(s.refused("load.set", {{"output", 33}, {"load", "short"}}) && s.refused("load.set", {{"output", 1}}));
    CHECK(s.refused("input.set", {{"input", 0}, {"volts", 1}}) && s.refused("input.set", {{"input", 1}}));
    CHECK(s.refused("battery.set", json::object()));
}

TEST(pdm32_spec_the_data_stream_is_the_pdms_frames_only) {
    Served s;
    pdm32::Instance& pdm = s.pdm();
    const auto& message = pdm.dbc.messages.front();
    CHECK(!s.call("can.send", {{"id", message.id}, {"data", "0101010101010101"}}).contains("error"));
    CHECK(s.call("signals")["result"].empty() && pdm.can_node.frames == 0);

    common::CanFrame frame{};
    frame.id = uint32_t(message.id);
    frame.len = 8;
    pdm.board.can.send(*pdm.board.soc.mscan, frame, pdm.m().now());
    CHECK(!s.call("signals")["result"].empty() && pdm.can_node.frames == 1);
    CHECK(s.call("signals", {{"filter", "no such signal"}})["result"].empty());
    // both in the log, and from whom
    const json frames = s.call("can.recv")["result"]["frames"];
    CHECK(frames.size() == 2 && frames[0]["from_device"] == false && frames[1]["from_device"] == true);
}
