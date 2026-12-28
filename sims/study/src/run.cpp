#include "study/run.h"

#include <chrono>
#include <filesystem>
#include <mutex>
#include <system_error>

#include <spdlog/spdlog.h>

#include "agent_control/control_socket.h"
#include "agent_control/log_ring.h"
#include "agent_control/mcp_option.h"
#include "cli/interrupt.h"
#include "cli/output.h"
#include "core/core.h"
#include "study/methods.h"

namespace sim::study {

void add_options(cxxopts::Options& options, const std::string& app) {
    options.add_options()("store", "The annotations' file; default one for this firmware in the user's data directory",
                          cxxopts::value<std::string>())("method", "What to do, as an agent would call it; none lists them",
                                                         cxxopts::value<std::string>())(
        "params", "Its parameters, as JSON; or a lone word: what to look at, or for", cxxopts::value<std::string>());
    options.parse_positional({"method", "params"});
    options.positional_help("[METHOD [PARAMS]]");
    agent_control::addMcpOption(options, app);
}

namespace {

int serve(const std::string& socket_path, agent_control::Dispatcher& dispatcher) {
    // Each client has a thread; the decompiler takes one at a time.
    std::mutex mutex;
    agent_control::ControlSocket socket([&](std::string_view line) {
        const std::scoped_lock lock(mutex);
        return dispatcher.handleLine(line);
    });
    if (!socket.start(socket_path)) {
        SPDLOG_ERROR("cannot listen on '{}'", socket_path);
        return ::cli::kFailure;
    }
    ::cli::installInterruptHandler();
    agent_control::announceReady(socket_path);
    ::cli::waitForInterrupt([] {});
    socket.stop();
    return ::cli::kOk;
}

int call(::cli::Context& context, agent_control::Dispatcher& dispatcher) {
    const std::string method = context.stringOr("method", "");
    if (method.empty()) {
        const json reply = json::parse(dispatcher.handleLine(R"({"jsonrpc":"2.0","id":1,"method":"rpc.methods"})"));
        for (const auto& [name, summary] : reply.at("result").at("summaries").items()) {
            ::cli::out("{:<11} {}", name, summary.get<std::string>());
        }
        return ::cli::kOk;
    }
    const std::string text = context.stringOr("params", "");
    json params = json::object();
    if (text.starts_with('{')) {
        params = json::parse(text, nullptr, false);
        if (params.is_discarded()) {
            SPDLOG_ERROR("the parameters are not JSON: {}", text);
            return ::cli::kUsage;
        }
    } else if (!text.empty()) {
        const std::string_view name = word_parameter(method);
        if (name.empty()) {
            SPDLOG_ERROR("the parameters of {} have to be JSON", method);
            return ::cli::kUsage;
        }
        params[std::string(name)] = text;
    }
    const json reply = json::parse(
        dispatcher.handleLine(json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}}.dump()));
    if (reply.contains("error")) {
        SPDLOG_ERROR("{}", reply["error"].value("message", "failed"));
        return ::cli::kFailure;
    }
    const json& result = reply.at("result");
    if (result.contains("c") && !context.json()) {
        ::cli::out("{}", result["c"].get<std::string>());
    } else {
        ::cli::out("{}", result.dump(2));
    }
    return ::cli::kOk;
}

}  // namespace

namespace {
// This executable, by its file: it changes whenever that is built again.
std::string this_build() {
    std::error_code error;
    const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", error);
    // In nanoseconds, because libc++'s file clock counts in __int128, which has no to_string.
    const auto time = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::filesystem::last_write_time(self, error).time_since_epoch())
                          .count();
    const auto size = std::filesystem::file_size(self, error);
    return error ? std::string() : std::to_string(time) + " " + std::to_string(size);
}
}  // namespace

int run(::cli::Context& context, const Subject& subject) {
    const auto socket = agent_control::mcpSocketPath(context.args(), subject.app);
    if (socket) {
        agent_control::installLogRing();
    } else {
        // stdout is the answer's
        core::setupLogging({.program = subject.app, .debug = context.debug(), .stderr_only = true});
    }
    try {
        const std::string path = context.stringOr("store", "");
        annotations::Store store(path.empty() ? annotations::default_path(subject.firmware) : std::filesystem::path(path),
                                 subject.firmware);
        SPDLOG_INFO("annotations in {}", store.path().string());
        Study study(subject.program, subject.entries, store, {.build = this_build()});
        agent_control::Dispatcher dispatcher(subject.app);
        register_methods(dispatcher, study);
        return socket ? serve(*socket, dispatcher) : call(context, dispatcher);
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
}

}  // namespace sim::study
