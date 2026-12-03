#include "verbs.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>

#include <memory>

#include <spdlog/spdlog.h>

#include "agent_control/log_ring.h"
#include "agent_control/mcp_option.h"
#include "bd992/board/bd992.h"
#include "bd992/top/served.h"
#include "cli/interrupt.h"
#include "host/server.h"
#include "node_health/reporter.h"
#include "pub_sub/node_identity.h"

namespace bd992_sim::cli {

using namespace ::sim;

namespace {

std::optional<armv7::Engine> parse_engine(const std::string& text) {
    if (text == "interp") {
        return armv7::Engine::Interpreter;
    }
    if (text == "block") {
        return armv7::Engine::Block;
    }
    return std::nullopt;
}

// Bytes from one port, a line at a time, prefixed with the port's name.
struct Port {
    std::string name;
    std::string line;
    uint64_t bytes = 0;
    void put(uint8_t b) {
        ++bytes;
        if (b == '\n') {
            flush();
        } else if (b != '\r') {
            line += (b >= 0x20 && b < 0x7F) ? std::string(1, char(b)) : fmt_byte(b);
        }
    }
    void flush() {
        if (!line.empty()) {
            std::printf("%s: %s\n", name.c_str(), line.c_str());
            line.clear();
        }
    }
    static std::string fmt_byte(uint8_t b) {
        char text[8];
        std::snprintf(text, sizeof text, "\\x%02x", b);
        return text;
    }
};

}  // namespace

void addServeOptions(cxxopts::Options& options) {
    options.add_options()("c,config", "The serve config (YAML); see sims/host/serve_config.h",
                          cxxopts::value<std::string>())(
        "stepped", "Time moves only when an agent says (run, step), not with the wall clock")(
        "timg", "The firmware (.timg); default $BD992_TIMG", cxxopts::value<std::string>())(
        "symbols", "Symbol files for the debugger (JSON tables or ELF files), comma-separated",
        cxxopts::value<std::string>())("engine", "CPU engine: interp or block (default block)",
                                       cxxopts::value<std::string>())(
        "allow-write", "Let agents write memory and registers");
    agent_control::addMcpOption(options, "bd992_sim");
}

int runServe(::cli::Context& context) {
    const common::ServeSchema& schema = bd992::bd992_serve_schema();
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
    for (const char* key : {"timg", "symbols", "engine"}) {
        if (context.has(key)) {
            options.config.device[key] = context.stringOr(key, "");
        }
    }
    options.config.stepped = options.config.stepped || context.flag("stepped");
    if (const auto socket = agent_control::mcpSocketPath(context.args(), schema.app)) {
        options.control_socket = *socket;
        agent_control::installLogRing();
    }

    std::string timg = options.config.device_value("timg");
    if (timg.empty()) {
        const char* env = std::getenv("BD992_TIMG");
        timg = env ? env : "";
    }
    const std::string engine_text = options.config.device_value("engine");
    const auto engine = bd992::parse_engine(engine_text.empty() ? "block" : engine_text);
    if (timg.empty() || !engine) {
        SPDLOG_ERROR(timg.empty() ? "no .timg: --timg, timg: in the config, or $BD992_TIMG"
                                  : "engine: not interp or block");
        return ::cli::kFailure;
    }

    pub_sub::NodeIdentity identity(schema.app);
    node_health::HealthReporter health(schema.app);
    ::cli::installInterruptHandler();

    std::unique_ptr<common::BoardServer> server;
    try {
        bd992::Bd992Options device;
        device.timg = timg;
        const std::string symbols = options.config.device_value("symbols");
        for (size_t start = 0; start < symbols.size();) {
            const size_t comma = std::min(symbols.find(',', start), symbols.size());
            if (comma > start) {
                device.symbols.push_back(symbols.substr(start, comma - start));
            }
            start = comma + 1;
        }
        device.engine = *engine;
        device.allow_write = context.flag("allow-write");
        server = std::make_unique<common::BoardServer>(options, std::make_unique<bd992::Bd992Served>(device));
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
    server->run(
        [&]() {
            SPDLOG_INFO("[sim] bd992: {}, {} time", server->describe_ports(),
                        server->options().config.stepped ? "stepped" : "real");
            health.markReady();
            if (!options.control_socket.empty()) {
                agent_control::announceReady(options.control_socket);
            }
        },
        [&]() { health.kick(); });
    SPDLOG_INFO("[sim] stopping");
    return ::cli::kOk;
}

void addRunOptions(cxxopts::Options& options) {
    options.add_options()("timg", "The firmware (.timg); default $BD992_TIMG", cxxopts::value<std::string>())(
        "seconds", "Simulated seconds to run (default 5)", cxxopts::value<double>())(
        "engine", "CPU engine: interp or block (default block)", cxxopts::value<std::string>());
    options.parse_positional({"timg"});
    options.positional_help("TIMG");
}

int runRun(::cli::Context& context) {
    std::string timg = context.stringOr("timg", "");
    if (timg.empty()) {
        const char* env = std::getenv("BD992_TIMG");
        timg = env ? env : "";
    }
    const auto engine = parse_engine(context.stringOr("engine", "block"));
    if (timg.empty() || !engine) {
        std::fprintf(stderr, "bd992_sim run: %s\n", timg.empty() ? "no .timg" : "engine: not interp or block");
        return ::cli::kUsage;
    }
    bd992::BoardConfig config;
    config.engine = *engine;
    bd992::Board board(config);
    try {
        board.install_file(timg);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "bd992_sim: %s\n", e.what());
        return ::cli::kFailure;
    }

    Port ports[2 + bd992::kPlUarts];
    for (size_t k = 0; k < 2; ++k) {
        ports[k].name = "uart" + std::to_string(k);
        board.soc.uart[k]->on_transmit = [&p = ports[k]](uint8_t b) { p.put(b); };
    }
    for (size_t k = 0; k < bd992::kPlUarts; ++k) {
        ports[2 + k].name = "pl.uart" + std::to_string(k);
        board.pl_uart[k]->on_transmit = [&p = ports[2 + k]](uint8_t b) { p.put(b); };
    }

    const zynq7000::boot::Plan plan = board.power_on();
    if (plan.error != zynq7000::boot::Error::None) {
        std::fprintf(stderr, "bd992_sim: the BootROM refused the flash: %s\n",
                     std::string(zynq7000::boot::describe(plan.error)).c_str());
        return ::cli::kFailure;
    }

    const double seconds = context.doubleOr("seconds", 5.0);
    const auto t0 = std::chrono::steady_clock::now();
    const armv7::Stop stop = board.soc.machine.run_until(uint64_t(seconds * double(bd992::kCoreHz)));
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    for (Port& p : ports) {
        p.flush();
    }
    std::fflush(stdout);
    std::fprintf(stderr, "bd992_sim: %.3f s simulated in %.1f s; PL %s; pc core 0 0x%08x, core 1 0x%08x; bytes:",
                 double(board.soc.machine.time()) / double(bd992::kCoreHz), wall,
                 board.soc.devcfg->pl_configured() ? "configured" : "not configured",
                 board.soc.machine.core(0).state.pc, board.soc.machine.core(1).state.pc);
    for (const Port& p : ports) {
        std::fprintf(stderr, " %s %llu", p.name.c_str(), static_cast<unsigned long long>(p.bytes));
    }
    std::fprintf(stderr, "\n");
    return stop.kind == armv7::StopKind::Limit ? ::cli::kOk : ::cli::kFailure;
}

}  // namespace bd992_sim::cli
