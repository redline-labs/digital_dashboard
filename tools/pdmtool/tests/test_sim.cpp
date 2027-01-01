// pdmtool against the firmware itself. In this process: the example flashed into a simulated unit, which then does
// what the example says, and the backup flashed back. And over zenoh:, the way a unit in a car is reached, against
// `sim serve pdm32`: every verb that only reads, run as a command line, after which the unit's flash is untouched and
// only read requests have gone out. Skips without the firmware image; the second half also without a zenoh session.
#include <atomic>
#include <cstdio>
#include <thread>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "firmware_path.h"
#include "host/hosted_board.h"
#include "host/server.h"
#include "mctest/options.h"
#include "pdm32/config/image_set.h"
#include "pdm32/top/probe.h"
#include "pdm32/top/spec.h"
#include "pdmtool/files.h"
#include "pdmtool/flash.h"
#include "pub_sub/session_manager.h"
#include "run_tool.h"
#include "sim_link.h"

namespace {

using namespace std::chrono_literals;
using namespace sim::pdm32;
using pdmtool::test::run_tool;
using pdmtool::test::Scratch;

int failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

// --- in this process -------------------------------------------------------------------------------------------------

void flash_the_example() {
    InstanceConfig cfg;
    cfg.firmware_path = test::firmware_hex();
    cfg.images = config::images_from_json({{"rules", {{{"input", 1}, {"output", 5}}}}}, "");
    Instance unit(cfg);
    unit.run_until_seconds(0.3);
    test::SimLink link(unit);

    const auto volts = [&](int input, double v) {
        check(set_name(unit, "in[" + std::to_string(input) + "].v", v, false).empty(), "the input can be set");
    };
    const auto on = [&](int output) {
        std::string error;
        return read_name(unit, "out[" + std::to_string(output) + "].pin", error) == 1.0;
    };
    // The ECU: temperature and whether the engine runs, at 20 Hz.
    const auto run = [&](std::optional<std::pair<int, bool>> ecu, int steps) {
        for (int i = 0; i < steps; ++i) {
            if (ecu) {
                helpers::CanFrame f;
                f.id = 0x640;
                f.len = 8;
                f.data[0] = static_cast<uint8_t>(ecu->first);
                f.data[1] = ecu->second ? 1 : 0;
                link.send(f);
            }
            link.pass(50ms);
            while (link.receive(pdm_protocol::Duration{0})) {
            }
        }
    };

    const Scratch dir;
    const pdmtool::FlashPlan plan{
        .configuration = pdmtool::load_configuration(PDM_EXAMPLE), .serial = std::nullopt, .backups = dir / "backups"};
    const auto yes = [](const std::string&) { return true; };
    const auto quiet = [](std::string_view) {};
    for (int input = 1; input <= 4; ++input) {
        volts(input, 12);  // the example's switches are to ground: all open
    }
    const auto backup = pdmtool::flash(link, plan, yes, quiet);
    check(backup.has_value(), "flashed");

    run({{70, true}}, 20);
    check(!on(1) && !on(2) && !on(9) && !on(10), "switches open: everything off");
    volts(1, 0);
    run({{70, true}}, 20);
    check(on(1) && !on(2), "ignition, engine running: the pump and not the fan");
    run({{70, false}}, 20);
    check(!on(1), "engine stopped: no pump");
    volts(4, 0);
    run({{70, false}}, 20);
    check(on(1), "the override: the pump");
    run({{92, true}}, 20);
    check(!on(2), "92 C on the way up: no fan yet");
    run({{97, true}}, 20);
    check(on(2), "97 C: the fan");
    run({{92, true}}, 20);
    check(on(2), "92 C on the way down: still the fan");
    run({{80, true}}, 20);
    check(!on(2), "80 C: no fan");
    run(std::nullopt, 100);
    check(on(2), "the ECU has gone quiet: the fan");
    volts(2, 0);
    volts(3, 0);
    run(std::nullopt, 10);
    check(on(9), "the brake light");
    int changes = 0;
    bool last = on(10);
    for (int i = 0; i < 80; ++i) {
        run(std::nullopt, 1);
        changes += on(10) != last ? 1 : 0;
        last = on(10);
    }
    check(changes >= 12 && changes <= 20, "the rain light flashes at 2 Hz: " + std::to_string(changes) + " in 4 s");

    pdmtool::FlashPlan back = plan;
    back.configuration = pdmtool::load_configuration(*backup / "config.bin");
    check(pdmtool::flash(link, back, yes, quiet).has_value(), "the backup flashed back");
    const auto* block = cfg.images.find("config");
    const auto& memory = unit.m().mem.bytes;
    check(std::equal(block->bytes.begin(), block->bytes.end(), memory.begin() + 0x1E20), "and it is what was there");
}

// --- over zenoh ------------------------------------------------------------------------------------------------------

nlohmann::json call(sim::common::BoardServer& server, const std::string& method) {
    return nlohmann::json::parse(server.dispatcher().handleLine(
        nlohmann::json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}}.dump()))["result"];
}

void read_over_zenoh() {
    using namespace sim::common;
    const Scratch dir;
    const std::string scenario = dir / "example.json";
    pdmtool::write_text(scenario, nlohmann::json{{"name", "example"}, {"config", {{"pdm", PDM_EXAMPLE}}}}.dump());

    const std::string prefix = "test/pdmtool/p" + std::to_string(::getpid());
    ServeOptions options;
    options.schema = serve_schema(sim::pdm32::kSpec);
    options.config = default_serve_config(options.schema);
    options.config.can[0].bridge.rxKey = prefix + "/rx";
    options.config.can[0].bridge.txKey = prefix + "/tx";
    options.config.device["firmware"] = test::firmware_hex();
    options.config.device["scenario"] = scenario;
    BoardServer server(options, std::make_unique<HostedBoard>(sim::pdm32::kSpec, BoardSettings{.values = options.config.device}));
    std::atomic<bool> ready{false};
    std::thread loop([&] { server.run([&] { ready = true; }); });
    while (!ready) {
        std::this_thread::sleep_for(5ms);
    }

    const auto tool = [&](std::vector<std::string> args) {
        args.insert(args.end(), {"--channel", "zenoh:" + prefix});
        return run_tool(args);
    };
    check(tool({"scan"}) == 0, "scan");
    check(tool({"status"}) == 0, "status");
    check(tool({"pull", "--serial", "1", "--out", dir / "pulled.pdm", "--raw", dir / "pulled.bin"}) == 0, "pull");
    check(pdmtool::read_text(dir / "pulled.pdm") == pdmtool::read_text(PDM_EXAMPLE), "pulled the example");
    check(tool({"verify", PDM_EXAMPLE}) == 0, "verify: the same");
    auto other = pdmtool::load_configuration(dir / "pulled.bin").data;
    check(other == pdmtool::load_configuration(PDM_EXAMPLE).data, "the raw image is the compiled example");
    const auto rules = config::images_from_json({{"rules", {{{"input", 1}, {"output", 5}}}}}, "");
    pdmtool::write_bytes(dir / "other.bin", rules.find("config")->bytes);
    check(tool({"verify", dir / "other.bin"}) == 1, "verify: different");
    check(tool({"flash", PDM_EXAMPLE, "--yes"}) == 2, "flash: refused");

    const std::filesystem::path out = dir / "dump";
    check(tool({"dump", "--out", out, "--range", "0462-04FF", "--range", "1E20-7FFF"}) == 0, "dump");
    const auto manifest = nlohmann::json::parse(pdmtool::read_text(out / "manifest.json"));
    check(manifest["config"].value("crc_ok", false) && manifest["current_cal"].value("crc_ok", false),
          "both blocks' CRCs check");
    check(manifest["requests_sent"] == nlohmann::json::array({8, 9, 14}), "only flow, connect and read");
    check(manifest["model"] == "PDM32" && manifest["serial"] == 1, "the unit it is of");
    check(pdmtool::read_text(out / "config.pdm") == pdmtool::read_text(PDM_EXAMPLE), "the stored file is in the dump");
    const auto loaded = config::images_from_json({{"pdm", PDM_EXAMPLE}}, "");
    for (const char* name : {"config", "current_cal", "factory"}) {
        // The dumped factory block runs to its end; the loaded one may be shorter.
        const auto& block = loaded.find(name)->bytes;
        const auto dumped = pdmtool::read_bytes(out / (std::string(name) + ".bin"));
        check(dumped.size() >= block.size() && std::equal(block.begin(), block.end(), dumped.begin()),
              std::string(name) + ": the dump is the image the simulator loaded");
    }

    const auto status = call(server, "status");
    check(status["flash_bytes_programmed"] == 0 && status["flash_erases"] == 0, "the unit's flash is untouched");
    server.stop();
    loop.join();
}

}  // namespace

int main(int argc, char** argv) {
    const auto others = mctest::parse_options(argc, argv);
    if (!others || !others->empty()) {
        return 2;
    }
    if (test::firmware_hex().empty()) {
        std::fprintf(stderr, "SKIP: no firmware image\n");
        return PROJECT_TEST_SKIP_CODE;
    }
    try {
        flash_the_example();
        if (pub_sub::SessionManager::getOrCreate()) {
            read_over_zenoh();
        } else {
            std::fprintf(stderr, "no zenoh session could be opened on this host: that half is skipped\n");
        }
    } catch (const std::exception& e) {
        check(false, e.what());
    }
    std::fprintf(stderr, "%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
