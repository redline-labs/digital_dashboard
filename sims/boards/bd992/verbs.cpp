#include "bd992/verbs.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include <memory>

#include <spdlog/spdlog.h>

#include "agent_control/log_ring.h"
#include "agent_control/mcp_option.h"
#include "armv7/profile.h"
#include "bd992/board/bd992.h"
#include "bd992/top/served.h"
#include "cli/interrupt.h"
#include "cli/output.h"
#include "host/server.h"
#include "node_health/reporter.h"
#include "pub_sub/node_identity.h"

namespace bd992_sim::cli {

using namespace ::sim;

namespace {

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

// The .timg to install: the one named, else $BD992_TIMG -- unless a flash file already holds the firmware, which
// the environment's default would otherwise reinstall over on every start.
std::string firmware_path(const std::string& named, const std::string& flash) {
    if (!named.empty()) {
        return named;
    }
    std::error_code ec;
    if (!flash.empty() && std::filesystem::exists(flash, ec)) {
        return {};
    }
    const char* env = std::getenv("BD992_TIMG");
    return env ? env : "";
}

}  // namespace

void addServeOptions(cxxopts::Options& options) {
    options.add_options()("c,config", "The serve config (YAML); see sims/host/serve_config.h",
                          cxxopts::value<std::string>())(
        "stepped", "Time moves only when an agent says (run, step), not with the wall clock")(
        "timg", "The firmware (.timg); default $BD992_TIMG", cxxopts::value<std::string>())(
        "flash", "Keep the flash in FILE: created from the .timg, or loaded with the .timg installed over it",
        cxxopts::value<std::string>())(
        "symbols", "Symbol files for the debugger (JSON tables or ELF files), comma-separated",
        cxxopts::value<std::string>())("engine", "CPU engine: interp, block or jit (default jit)",
                                       cxxopts::value<std::string>())(
        "allow-write", "Let agents write memory and registers")(
        "forward", "Host ports to the receiver's Ethernet ports, host:device comma-separated (e.g. 5017:5017)",
        cxxopts::value<std::string>());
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
    for (const char* key : {"timg", "flash", "symbols", "engine", "forward"}) {
        if (context.has(key)) {
            options.config.device[key] = context.stringOr(key, "");
        }
    }
    options.config.stepped = options.config.stepped || context.flag("stepped");
    if (const auto socket = agent_control::mcpSocketPath(context.args(), schema.app)) {
        options.control_socket = *socket;
        agent_control::installLogRing();
    }

    const std::string flash = options.config.device_value("flash");
    const std::string timg = firmware_path(options.config.device_value("timg"), flash);
    const std::string engine_text = options.config.device_value("engine");
    const auto engine = bd992::parse_engine(engine_text.empty() ? "jit" : engine_text);
    if ((timg.empty() && flash.empty()) || !engine) {
        SPDLOG_ERROR(!engine ? "engine: not interp, block or jit"
                             : "no .timg: --timg, timg: in the config, or $BD992_TIMG");
        return ::cli::kFailure;
    }

    pub_sub::NodeIdentity identity(schema.app);
    node_health::HealthReporter health(schema.app);
    ::cli::installInterruptHandler();

    std::unique_ptr<common::BoardServer> server;
    try {
        bd992::Bd992Options device;
        device.timg = timg;
        device.flash = flash;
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
        const auto forwards = host::net::parse_forwards(options.config.device_value("forward"));
        if (!forwards) {
            SPDLOG_ERROR("forward: not host:device port pairs, comma-separated");
            return ::cli::kUsage;
        }
        device.forwards = *forwards;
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

// Core 0 alone, one instruction at a time through the interpreter, from the BootROM's hand-over: before each
// instruction one line of pc, cpsr and r0-r14 in hex. The other core stays parked where the ROM left it, which is
// where it is until the boot monitor releases it. For holding the boot to another emulator's trace.
int write_trace(bd992::Board& board, const std::string& path, uint64_t count, uint64_t skip, uint64_t every) {
    std::FILE* f = std::fopen(path.c_str(), "w");
    if (!f) {
        std::fprintf(stderr, "bd992_sim: cannot write %s\n", path.c_str());
        return ::cli::kFailure;
    }
    armv7::Machine& m = board.soc.machine;
    const armv7::CpuState& s = m.core(0).state;
    for (uint64_t k = 0; k < skip; ++k) {
        bool executed = false;
        m.step_instruction(0, bd992::kCoreHz, &executed);
        if (!executed) {
            std::fprintf(stderr, "bd992_sim: core 0 stopped after %llu skipped instructions\n",
                         static_cast<unsigned long long>(k));
            break;
        }
    }
    uint64_t written = 0;
    for (uint64_t n = 0; written < count; ++n) {
        if (n % every == 0) {
            std::fprintf(f, "%08x %08x", s.pc, s.cpsr);
            for (size_t k = 0; k < 15; ++k) {
                std::fprintf(f, " %08x", s.r[k]);
            }
            std::fputc('\n', f);
            ++written;
        }
        bool executed = false;
        m.step_instruction(0, bd992::kCoreHz, &executed);
        if (!executed) {  // asleep for a whole simulated second
            std::fprintf(stderr, "bd992_sim: core 0 stopped after %llu instructions\n",
                         static_cast<unsigned long long>(written));
            break;
        }
    }
    std::fclose(f);
    std::fprintf(stderr, "bd992_sim: %llu instructions traced to %s\n", static_cast<unsigned long long>(written),
                 path.c_str());
    return ::cli::kOk;
}

void addRunOptions(cxxopts::Options& options) {
    options.add_options()("timg", "The firmware (.timg); default $BD992_TIMG", cxxopts::value<std::string>())(
        "flash", "Keep the flash in FILE, as serve does", cxxopts::value<std::string>())(
        "seconds", "Simulated seconds to run (default 5)", cxxopts::value<double>())(
        "engine", "CPU engine: interp, block or jit (default jit)", cxxopts::value<std::string>())(
        "bench", "Print the real-time factor and the guest instruction rate")(
        "trace", "Write core 0's state before each instruction to FILE, from power-on (with --app: from the app's "
                 "entry), and stop",
        cxxopts::value<std::string>())("trace-count", "Instructions to trace (default 100000)",
                                       cxxopts::value<uint64_t>())(
        "trace-skip", "Instructions to run before the trace starts (default 0)", cxxopts::value<uint64_t>())(
        "trace-every", "Write one line in N (default 1); --trace-count counts lines written",
        cxxopts::value<uint64_t>())(
        "profile", "Record what ran (executed ranges, indirect branches with counts) and write it to FILE",
        cxxopts::value<std::string>())(
        "dump-cores", "At the end, print each core's instruction count, pc, cpsr and r0-r14 to stdout")(
        "app", "When core 0 first reaches --app-at, replace RAM from --app-base with FILE: a rebuilt application "
               "image, entered at the same instant and in the same device state as the one the .timg carries",
        cxxopts::value<std::string>())("app-at", "The pc --app is loaded at (default 0x100840, the app's entry)",
                                       cxxopts::value<std::string>())(
        "app-base", "Where --app is loaded (default 0x100000)", cxxopts::value<std::string>());
    options.parse_positional({"timg"});
    options.positional_help("TIMG");
}

int runRun(::cli::Context& context) {
    const std::string flash = context.stringOr("flash", "");
    const std::string timg = firmware_path(context.stringOr("timg", ""), flash);
    const auto engine = bd992::parse_engine(context.stringOr("engine", "jit"));
    if ((timg.empty() && flash.empty()) || !engine) {
        std::fprintf(stderr, "sim run bd992: %s\n", timg.empty() ? "no .timg" : "engine: not interp, block or jit");
        return ::cli::kUsage;
    }
    bd992::BoardConfig config;
    config.engine = *engine;
    bd992::Board board(config);
    try {
        if (flash.empty()) {
            board.install_file(timg);
        } else {
            board.open_flash_file(flash, timg);
        }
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

    const std::string trace = context.stringOr("trace", "");
    if (!trace.empty() && context.stringOr("app", "").empty()) {
        return write_trace(board, trace, context.uintOr("trace-count", 100'000), context.uintOr("trace-skip", 0),
                           std::max<uint64_t>(1, context.uintOr("trace-every", 1)));
    }

    // Recording runs the block engine's loop whatever engine is configured (see armv7/profile.h), so a profiled
    // run is slower, and executes the same instructions as one without.
    const std::string profile_path = context.stringOr("profile", "");
    armv7::Profile profile;
    if (!profile_path.empty()) {
        board.soc.machine.set_profile(&profile);
    }

    // --app: the monitor inflates whatever the .timg carries, and how long that takes depends on the bytes; swapping
    // the image in at the entry keeps two runs of different images on the same clock from there on.
    std::vector<uint8_t> app;
    const std::string app_path = context.stringOr("app", "");
    const uint32_t app_at = uint32_t(std::stoul(context.stringOr("app-at", "0x100840"), nullptr, 0));
    const uint32_t app_base = uint32_t(std::stoul(context.stringOr("app-base", "0x100000"), nullptr, 0));
    if (!app_path.empty()) {
        std::ifstream in(app_path, std::ios::binary);
        app.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        if (app.empty() || app.size() % 4 != 0) {
            std::fprintf(stderr, "bd992_sim: %s: empty, unreadable or not a whole number of words\n", app_path.c_str());
            return ::cli::kFailure;
        }
        board.soc.machine.watch_pc(app_at, true);
    }

    const double seconds = context.doubleOr("seconds", 5.0);
    const uint64_t until = uint64_t(seconds * double(bd992::kCoreHz));
    const auto t0 = std::chrono::steady_clock::now();
    armv7::Stop stop = board.soc.machine.run_until(until);
    if (!app.empty()) {
        if (stop.kind != armv7::StopKind::Watch) {
            std::fprintf(stderr, "bd992_sim: --app: 0x%08x was not reached\n", app_at);
            return ::cli::kFailure;
        }
        board.soc.machine.watch_pc(app_at, false);
        for (size_t k = 0; k < app.size(); k += 4) {
            const uint32_t w = uint32_t(app[k]) | uint32_t(app[k + 1]) << 8 | uint32_t(app[k + 2]) << 16 |
                               uint32_t(app[k + 3]) << 24;
            if (!board.soc.machine.bus_write(app_base + uint32_t(k), 4, w)) {
                std::fprintf(stderr, "bd992_sim: --app: nothing at 0x%08zx\n", app_base + k);
                return ::cli::kFailure;
            }
        }
        board.soc.machine.memory_changed(app_base, uint32_t(app.size()));
        std::fprintf(stderr, "bd992_sim: --app: %zu bytes loaded at 0x%08x, entered at cycle %llu\n", app.size(),
                     app_base, static_cast<unsigned long long>(board.soc.machine.time()));
        if (!trace.empty()) {  // with --app, the trace starts at the entry, in the image just loaded
            return write_trace(board, trace, context.uintOr("trace-count", 100'000), context.uintOr("trace-skip", 0),
                           std::max<uint64_t>(1, context.uintOr("trace-every", 1)));
        }
        stop = board.soc.machine.run_until(until);
    }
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
    if (!board.flash_file_error().empty()) {
        std::fprintf(stderr, "bd992_sim: %s: %s\n", flash.c_str(), board.flash_file_error().c_str());
        return ::cli::kFailure;
    }
    if (!profile_path.empty()) {
        board.soc.machine.set_profile(nullptr);
        std::ofstream out(profile_path);
        profile.write(out);
        if (!out) {
            std::fprintf(stderr, "bd992_sim: cannot write %s\n", profile_path.c_str());
            return ::cli::kFailure;
        }
        std::fprintf(stderr, "bd992_sim: profile: %llu bytes of code ran, %llu indirect edges, to %s\n",
                     static_cast<unsigned long long>(profile.bytes()),
                     static_cast<unsigned long long>(profile.edge_count()), profile_path.c_str());
    }
    // For comparing two runs: the sim is deterministic, so two images that behave alike stop with alike cores.
    if (context.flag("dump-cores")) {
        for (unsigned c = 0; c < zynq7000::kCores; ++c) {
            const auto& st = board.soc.machine.core(c).state;
            ::cli::out("core {} instructions {} pc {:08x} cpsr {:08x}", c, st.instructions, st.pc, st.cpsr);
            for (size_t k = 0; k < 15; ++k) {
                ::cli::out(" r{} {:08x}", k, st.r[k]);
            }
            ::cli::out("\n");
        }
    }
    if (context.flag("bench")) {
        uint64_t instructions = 0;
        for (unsigned c = 0; c < zynq7000::kCores; ++c) {
            instructions += board.soc.machine.core(c).state.instructions;
        }
        const double simulated = double(board.soc.machine.time()) / double(bd992::kCoreHz);
        ::cli::out("engine {}: {:.3f} s simulated in {:.2f} s, real-time factor {:.3f}, {:.1f} M guest instructions/s\n",
                   context.stringOr("engine", "jit"), simulated, wall, simulated / wall,
                   double(instructions) / wall / 1e6);
    }
    return stop.kind == armv7::StopKind::Limit ? ::cli::kOk : ::cli::kFailure;
}

}  // namespace bd992_sim::cli
