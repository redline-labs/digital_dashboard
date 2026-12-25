#include "blackbox/verbs.h"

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
#include "blackbox/top/served.h"
#include "host/candump.h"
#include "host/server.h"
#include "node_health/reporter.h"
#include "pub_sub/node_identity.h"

namespace blackbox::cli {

using namespace ::sim;
using ::sim::blackbox::BlackboxOptions;

namespace {

void addDeviceOptions(cxxopts::Options& options) {
    options.add_options()("dump", "The directory of a unit's flash dump (flash_C00000.bin and the others); default $BLACKBOX_DUMP",
                          cxxopts::value<std::string>())(
        "eeprom", "A raw image of its EEPROM, 512 bytes; default $BLACKBOX_EEPROM, else erased",
        cxxopts::value<std::string>())(
        "eeprom-out", "Write the EEPROM here at the end, with what the box stored in it",
        cxxopts::value<std::string>())(
        "engine", "CPU engine: interp, block or jit (default the fastest here)", cxxopts::value<std::string>());
}

// The images and the engine, from `value` (an option or a config's key) or the environment. False, having
// said why, when they do not make a box.
template <class Value>
bool device_options(Value value, BlackboxOptions& out) {
    const auto or_env = [](std::string text, const char* name) {
        const char* env = text.empty() ? std::getenv(name) : nullptr;
        return env ? std::string(env) : text;
    };
    out.dump = or_env(value("dump"), "BLACKBOX_DUMP");
    out.eeprom = or_env(value("eeprom"), "BLACKBOX_EEPROM");
    if (out.dump.empty()) {
        SPDLOG_ERROR("no flash dump: --dump, dump: in the config, or $BLACKBOX_DUMP");
        return false;
    }
    if (const std::string text = value("engine"); !text.empty()) {
        const auto engine = c166::parse_engine(text);
        if (!engine) {
            SPDLOG_ERROR("engine: not interp, block or jit");
            return false;
        }
        out.engine = *engine;
    }
    return true;
}

// --eeprom-out, if it was given. False, having said why, when the file could not be written.
bool save_eeprom(::cli::Context& context, const ::sim::blackbox::Blackbox& box) {
    const std::string path = context.stringOr("eeprom-out", "");
    if (path.empty()) {
        return true;
    }
    const auto cells = box.eeprom();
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
    agent_control::addMcpOption(options, "blackbox_sim");
}

int runServe(::cli::Context& context) {
    const common::ServeSchema& schema = ::sim::blackbox::serve_schema();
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

    BlackboxOptions device;
    if (!device_options([&](const char* key) { return options.config.device_value(key); }, device)) {
        return ::cli::kFailure;
    }
    device.symbols = common::split_paths(options.config.device_value("symbols"));
    device.allow_write = context.flag("allow-write");

    pub_sub::NodeIdentity identity(schema.app);
    node_health::HealthReporter health(schema.app);
    ::cli::installInterruptHandler();

    std::unique_ptr<common::BoardServer> server;
    const ::sim::blackbox::Blackbox* box = nullptr;  // the server's
    try {
        auto board = std::make_unique<::sim::blackbox::BlackboxServed>(device);
        box = &board->blackbox();
        server = std::make_unique<common::BoardServer>(options, std::move(board));
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
    server->run(
        [&]() {
            SPDLOG_INFO("[sim] blackbox: {}, {} time", server->describe_ports(),
                        server->options().config.stepped ? "stepped" : "real");
            health.markReady();
            if (!options.control_socket.empty()) {
                agent_control::announceReady(options.control_socket);
            }
        },
        [&]() { health.kick(); });
    SPDLOG_INFO("[sim] stopping");
    return save_eeprom(context, *box) ? ::cli::kOk : ::cli::kFailure;
}

void addRunOptions(cxxopts::Options& options) {
    addDeviceOptions(options);
    options.add_options()("seconds", "Simulated seconds to run (default 2)", cxxopts::value<double>())(
        "candump-in", "Frames to send to the box (candump log), the first at 0.3 s", cxxopts::value<std::string>())(
        "profile", "Record what the firmware runs and uses, for `sim study blackbox runs.add`, and write it to FILE",
        cxxopts::value<std::string>());
    options.parse_positional({"dump"});
    options.positional_help("DUMP");
}

int runRun(::cli::Context& context) {
    BlackboxOptions device;
    if (!device_options([&](const char* key) { return context.stringOr(key, ""); }, device)) {
        return ::cli::kUsage;
    }
    const double seconds = context.doubleOr("seconds", 2.0);
    if (!(seconds > 0)) {
        SPDLOG_ERROR("seconds: more than 0");
        return ::cli::kUsage;
    }
    // stdout is the frames'
    core::setupLogging({.program = "blackbox_sim", .debug = context.debug(), .stderr_only = true});
    try {
        const auto box = ::sim::blackbox::make_blackbox(device);
        c166::Machine& m = box->m();
        const uint64_t hz = m.cfg.clock_hz;
        common::CanListener printer(0, [hz](const common::CanFrame& f, int bus, uint64_t now) {
            std::printf("%s\n", common::format_candump(f, bus, now, hz).c_str());
        });
        box->can_bus.attach(printer);
        if (context.has("candump-in")) {
            m.add_timed(std::make_shared<common::CanInjector>(
                std::vector<common::CanBus*>{&box->can_bus},
                common::read_candump(context.stringOr("candump-in", ""), hz)));
        }
        const std::string profile = context.stringOr("profile", "");
        const std::string firmware = ::sim::blackbox::firmware_hash(m.core());
        c166::Recorder recorder;
        if (!profile.empty()) {
            m.record(&recorder);
        }
        const auto start = std::chrono::steady_clock::now();
        const c166::Stop stop = m.run_until(uint64_t(seconds * double(hz)));
        const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::fflush(stdout);
        SPDLOG_INFO("{:.3f} s simulated in {:.3f} s, {} frames sent, pc 0x{:06X}{}", m.seconds(), wall,
                    box->soc.can->frames_sent(0), m.cpu().pc,
                    stop.kind == c166::StopKind::Limit ? "" : ": stopped at an instruction that is not modelled");
        if (!profile.empty()) {
            m.record(nullptr);
            ::sim::blackbox::save_profile(profile, recorder, firmware);
        }
        const bool saved = save_eeprom(context, *box);
        return saved && stop.kind == c166::StopKind::Limit ? ::cli::kOk : ::cli::kFailure;
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
}

}  // namespace blackbox::cli
