#include "grayhill3k/verbs.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

#include <spdlog/spdlog.h>

#include "agent_control/log_ring.h"
#include "agent_control/mcp_option.h"
#include "cli/interrupt.h"
#include "core/core.h"
#include "grayhill3k/top/served.h"
#include "host/candump.h"
#include "host/server.h"
#include "node_health/reporter.h"
#include "pub_sub/node_identity.h"

namespace grayhill3k::cli {

using namespace ::sim;
using ::sim::grayhill3k::KeypadOptions;

namespace {

void addDeviceOptions(cxxopts::Options& options) {
    options.add_options()("flash", "A raw image of the keypad's flash; default $GRAYHILL3K_FLASH",
                          cxxopts::value<std::string>())(
        "eeprom", "A raw image of its EEPROM; default $GRAYHILL3K_EEPROM, else erased", cxxopts::value<std::string>())(
        "eeprom-out", "Write the EEPROM here at the end, with what the keypad stored in it",
        cxxopts::value<std::string>())(
        "variant", "The board: 8, 8b, 12, 15 or 20 keys (default 15); the EEPROM must be of the same",
        cxxopts::value<std::string>())("engine", "CPU engine: interp, block or jit (default the fastest here)",
                                       cxxopts::value<std::string>());
}

// The images, the variant and the engine, from `value` (an option or a config's key) or the environment. False, having
// said why, when they do not make a keypad.
template <class Value>
bool device_options(Value value, KeypadOptions& out) {
    const auto or_env = [](std::string text, const char* name) {
        const char* env = text.empty() ? std::getenv(name) : nullptr;
        return env ? std::string(env) : text;
    };
    out.flash = or_env(value("flash"), "GRAYHILL3K_FLASH");
    out.eeprom = or_env(value("eeprom"), "GRAYHILL3K_EEPROM");
    if (const std::string variant = value("variant"); !variant.empty()) {
        out.variant = variant;
    }
    if (out.flash.empty()) {
        SPDLOG_ERROR("no flash image: --flash, flash: in the config, or $GRAYHILL3K_FLASH");
        return false;
    }
    if (const std::string text = value("engine"); !text.empty()) {
        const auto engine = avr::parse_engine(text);
        if (!engine) {
            SPDLOG_ERROR("engine: not interp, block or jit");
            return false;
        }
        out.engine = *engine;
    }
    return true;
}

// --eeprom-out, if it was given. False, having said why, when the file could not be written.
bool save_eeprom(::cli::Context& context, const ::sim::grayhill3k::Keypad& keypad) {
    const std::string path = context.stringOr("eeprom-out", "");
    if (path.empty()) {
        return true;
    }
    const auto cells = keypad.soc.eeprom->contents();
    std::ofstream out(path, std::ios::binary);
    std::ranges::copy(cells, std::ostreambuf_iterator<char>(out));
    out.close();
    if (!out) {
        SPDLOG_ERROR("cannot write {}", path);
        return false;
    }
    SPDLOG_INFO("the EEPROM is in {}", path);
    return true;
}

}  // namespace

void addServeOptions(cxxopts::Options& options) {
    options.add_options()("c,config", "The serve config (YAML); see sims/host/serve_config.h",
                          cxxopts::value<std::string>())(
        "stepped", "Time moves only when an agent says (run, step), not with the wall clock")(
        "symbols", "Symbol files for the debugger (ELF, or JSON tables), comma-separated",
        cxxopts::value<std::string>())("allow-write", "Let agents write memory and registers");
    addDeviceOptions(options);
    agent_control::addMcpOption(options, "grayhill3k_sim");
}

int runServe(::cli::Context& context) {
    const common::ServeSchema& schema = ::sim::grayhill3k::serve_schema();
    common::ServeOptions options;
    options.schema = schema;
    options.config = common::default_serve_config(schema);
    if (context.has("config")) {
        auto config = common::load_serve_config(schema, context.stringOr("config", ""));
        if (!config) {
            return ::cli::kFailure;
        }
        options.config = std::move(*config);
    }
    for (const std::string& key : schema.device_keys) {
        if (context.has(key)) {
            options.config.device[key] = context.stringOr(key, "");
        }
    }
    options.config.stepped = options.config.stepped || context.flag("stepped");
    if (const auto socket = agent_control::mcpSocketPath(context.args(), schema.app)) {
        options.control_socket = *socket;
        agent_control::installLogRing();
    }

    KeypadOptions device;
    if (!device_options([&](const char* key) { return options.config.device_value(key); }, device)) {
        return ::cli::kFailure;
    }
    device.symbols = common::split_paths(options.config.device_value("symbols"));
    device.allow_write = context.flag("allow-write");

    pub_sub::NodeIdentity identity(schema.app);
    node_health::HealthReporter health(schema.app);
    ::cli::installInterruptHandler();

    std::unique_ptr<common::BoardServer> server;
    const ::sim::grayhill3k::Keypad* keypad = nullptr;  // the server's
    try {
        auto board = std::make_unique<::sim::grayhill3k::KeypadServed>(device);
        keypad = &board->keypad();
        server = std::make_unique<common::BoardServer>(options, std::move(board));
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
    server->run(
        [&]() {
            SPDLOG_INFO("[sim] grayhill3k: {}, {} time", server->describe_ports(),
                        server->options().config.stepped ? "stepped" : "real");
            health.markReady();
            if (!options.control_socket.empty()) {
                agent_control::announceReady(options.control_socket);
            }
        },
        [&]() { health.kick(); });
    SPDLOG_INFO("[sim] stopping");
    return save_eeprom(context, *keypad) ? ::cli::kOk : ::cli::kFailure;
}

void addRunOptions(cxxopts::Options& options) {
    addDeviceOptions(options);
    options.add_options()("seconds", "Simulated seconds to run (default 2)", cxxopts::value<double>())(
        "candump-in", "Frames to send to the keypad (candump log), the first at 0.3 s", cxxopts::value<std::string>());
    options.parse_positional({"flash"});
    options.positional_help("FLASH");
}

int runRun(::cli::Context& context) {
    KeypadOptions device;
    if (!device_options([&](const char* key) { return context.stringOr(key, ""); }, device)) {
        return ::cli::kUsage;
    }
    const double seconds = context.doubleOr("seconds", 2.0);
    if (!(seconds > 0)) {
        SPDLOG_ERROR("seconds: more than 0");
        return ::cli::kUsage;
    }
    // stdout is the frames'
    core::setupLogging({.program = "grayhill3k_sim", .debug = context.debug(), .stderr_only = true});
    try {
        const auto keypad = ::sim::grayhill3k::make_keypad(device);
        avr::Machine& m = keypad->m();
        const uint64_t hz = m.cfg.clock_hz;
        common::CanListener printer(0, [hz](const common::CanFrame& f, int bus, uint64_t now) {
            std::printf("%s\n", common::format_candump(f, bus, now, hz).c_str());
        });
        keypad->can_bus.attach(printer);
        if (context.has("candump-in")) {
            m.add_timed(std::make_shared<common::CanInjector>(
                std::vector<common::CanBus*>{&keypad->can_bus},
                common::read_candump(context.stringOr("candump-in", ""), hz)));
        }
        const auto start = std::chrono::steady_clock::now();
        const avr::Stop stop = m.run_until(uint64_t(seconds * double(hz)));
        const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::fflush(stdout);
        SPDLOG_INFO("{:.3f} s simulated in {:.3f} s, {} frames sent, pc 0x{:04X}{}", m.seconds(), wall,
                    keypad->soc.can->frames_sent(), 2 * m.cpu().pc,
                    stop.kind == avr::StopKind::Limit ? "" : ": stopped at an instruction the part does not have");
        const bool saved = save_eeprom(context, *keypad);
        return saved && stop.kind == avr::StopKind::Limit ? ::cli::kOk : ::cli::kFailure;
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
}

}  // namespace grayhill3k::cli
