#include "host/board_verbs.h"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include <spdlog/spdlog.h>

#include "agent_control/log_ring.h"
#include "agent_control/mcp_option.h"
#include "cli/interrupt.h"
#include "core/core.h"
#include "host/candump.h"
#include "host/hosted_board.h"
#include "host/server.h"
#include "node_health/reporter.h"
#include "pub_sub/node_identity.h"

namespace sim::common {

namespace {

void add_board_options(const BoardSpec& spec, cxxopts::Options& options) {
    for (const BoardOption& option : spec.options) {
        options.add_options()(std::string(option.key), std::string(option.help), cxxopts::value<std::string>());
    }
    options.add_options()("engine", "CPU engine: interp, block or jit (default the fastest here)",
                          cxxopts::value<std::string>());
}

const char* ending(TargetStopKind kind) {
    switch (kind) {
        case TargetStopKind::Time: return "";
        case TargetStopKind::PcWatch:
        case TargetStopKind::DataWatch: return ": stopped by the debugger";
        case TargetStopKind::Exit: return ": stopped";
        case TargetStopKind::Fault: return ": stopped at an instruction that cannot be run, or is not modelled";
    }
    return "";
}

}  // namespace

// ---------------------------------------------------------------------------------------------- serve

void add_serve_options(const BoardSpec& spec, cxxopts::Options& options) {
    options.add_options()("c,config", "The serve config (YAML); see sims/host/serve_config.h",
                          cxxopts::value<std::string>())(
        "stepped", "Time moves only when an agent says (run, step), not with the wall clock")(
        "symbols", "Symbol files for the debugger (ELF, or JSON tables), comma-separated",
        cxxopts::value<std::string>())("allow-write", "Let agents write memory and registers");
    add_board_options(spec, options);
    agent_control::addMcpOption(options, spec.app());
}

int run_serve(const BoardSpec& spec, ::cli::Context& context) {
    ServeOptions options;
    options.schema = serve_schema(spec);
    options.config = default_serve_config(options.schema);
    if (context.has("config")) {
        auto config = load_serve_config(options.schema, context.stringOr("config", ""));
        if (!config) {
            return ::cli::kFailure;
        }
        options.config = std::move(*config);
    }
    for (const std::string& key : options.schema.device_keys) {
        if (context.has(key)) {
            options.config.device[key] = context.stringOr(key, "");
        }
    }
    options.config.stepped = options.config.stepped || context.flag("stepped");
    if (const auto socket = agent_control::mcpSocketPath(context.args(), options.schema.app)) {
        options.control_socket = *socket;
        agent_control::installLogRing();
    }

    try {
        // before the node says that it is there: one that cannot start was never on the bus
        auto hosted = std::make_unique<HostedBoard>(
            spec, BoardSettings{.values = options.config.device, .allow_write = context.flag("allow-write")});
        Board& board = hosted->board();  // the server's

        const pub_sub::NodeIdentity identity(options.schema.app);
        node_health::HealthReporter health(options.schema.app);
        ::cli::installInterruptHandler();
        BoardServer server(options, std::move(hosted));
        server.run(
            [&]() {
                SPDLOG_INFO("[sim] {}: {}, {} time", spec.name, server.describe_ports(),
                            options.config.stepped ? "stepped" : "real");
                health.markReady();
                if (!options.control_socket.empty()) {
                    agent_control::announceReady(options.control_socket);
                }
            },
            [&]() { health.kick(); });
        SPDLOG_INFO("[sim] stopping");
        board.finish();
        return ::cli::kOk;
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
}

// ---------------------------------------------------------------------------------------------- run

void add_run_options(const BoardSpec& spec, cxxopts::Options& options) {
    add_board_options(spec, options);
    options.add_options()("seconds", "Simulated seconds to run (default 2)", cxxopts::value<double>())(
        "candump-in", "Frames to send to the board (candump log), the first at 0.3 s", cxxopts::value<std::string>())(
        "profile", "Record what the firmware runs and uses, and write it to FILE", cxxopts::value<std::string>());
    std::string first(spec.options.front().key);
    options.parse_positional({first});
    std::ranges::transform(first, first.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    options.positional_help(first);
}

int run_run(const BoardSpec& spec, ::cli::Context& context) {
    BoardSettings settings;
    for (const BoardOption& option : spec.options) {
        const std::string key(option.key);
        settings.values[key] = context.stringOr(key, "");
    }
    settings.values["engine"] = context.stringOr("engine", "");
    const double seconds = context.doubleOr("seconds", 2.0);
    if (!(seconds > 0)) {
        SPDLOG_ERROR("seconds: more than 0");
        return ::cli::kUsage;
    }
    // stdout is the frames'
    core::setupLogging({.program = spec.app(), .debug = context.debug(), .stderr_only = true});
    try {
        const std::unique_ptr<Board> board = make_board(spec, settings);
        DebugTarget& target = board->target();
        const uint64_t hz = target.ticks(1.0);
        std::vector<CanBus*> buses;
        std::vector<std::unique_ptr<CanListener>> printers;
        for (size_t port = 0; port < spec.can.size(); port++) {
            buses.push_back(&board->can_bus(port));
            printers.push_back(
                std::make_unique<CanListener>(int(port), [hz](const CanFrame& f, int bus, uint64_t now) {
                    std::printf("%s\n", format_candump(f, bus, now, hz).c_str());
                }));
            buses.back()->attach(*printers.back());
        }
        if (context.has("candump-in")) {
            if (buses.empty()) {
                throw SettingsError("candump-in: the board has no CAN port");
            }
            board->add_timed(std::make_shared<CanInjector>(buses, read_candump(context.stringOr("candump-in", ""), hz)));
        }
        const std::string profile = context.stringOr("profile", "");
        if (!profile.empty() && !target.set_profiling(true)) {
            throw SettingsError("profile: this board's CPU cannot record");
        }

        const auto start = std::chrono::steady_clock::now();
        const TargetStop stop = target.run_until(target.ticks(seconds));
        const std::chrono::duration<double> wall = std::chrono::steady_clock::now() - start;
        std::fflush(stdout);
        uint64_t sent = 0;
        for (size_t port = 0; port < spec.can.size(); port++) {
            sent += board->can_status(port).sent;
        }
        SPDLOG_INFO("{:.3f} s simulated in {:.3f} s, {} frames sent, pc 0x{:0{}X}{}", target.seconds(), wall.count(),
                    sent, target.pc(), target.address_digits(), ending(stop.kind));

        if (!profile.empty()) {
            target.set_profiling(false);
            if (std::string error; !target.write_profile(profile, error)) {
                throw std::runtime_error(error);
            }
        }
        board->finish();
        return stop.kind == TargetStopKind::Time ? ::cli::kOk : ::cli::kFailure;
    } catch (const SettingsError& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kUsage;
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
}

}  // namespace sim::common
