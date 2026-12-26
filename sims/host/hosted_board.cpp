#include "host/hosted_board.h"

#include <algorithm>
#include <span>

#include "helpers/hex.h"
#include "host/debug/methods.h"

namespace sim::common {

namespace {

constexpr size_t kSerialSendLimit = 65536;

}  // namespace

BoardSettings with_defaults(const BoardSpec& spec, BoardSettings settings) {
    for (const BoardOption& option : spec.options) {
        if (std::string& value = settings.values[std::string(option.key)]; value.empty()) {
            value = option.fallback;
        }
    }
    return settings;
}

std::unique_ptr<Board> make_board(const BoardSpec& spec, const BoardSettings& given) {
    const BoardSettings settings = with_defaults(spec, given);
    for (const BoardOption& option : spec.options) {
        const std::string key(option.key);
        if (option.required && settings.value(key).empty()) {
            throw SettingsError("no " + key + ": --" + key + ", or " + key + ": in the serve config");
        }
    }
    if (!settings.value("engine").empty() && !settings.engine()) {
        throw SettingsError("engine: not interp, block or jit");
    }
    std::unique_ptr<Board> board = spec.make(settings);
    load_source(board->target(), settings.symbol_files());
    return board;
}

Symbols load_symbols(const std::vector<std::string>& paths) {
    Symbols symbols;
    for (const std::string& path : paths) {
        symbols.merge(Symbols::load_any(path));
    }
    return symbols;
}

nlohmann::json to_json(const BoardSpec& spec) {
    json options = json::array();
    for (const BoardOption& o : spec.options) {
        json option{{"key", o.key}, {"help", o.help}, {"required", o.required}};
        if (!o.fallback.empty()) {
            option["default"] = o.fallback;
        }
        options.push_back(std::move(option));
    }
    json can = json::array();
    for (const BoardCanPort& p : spec.can) {
        can.push_back({{"port", p.name}, {"bus", p.bus}});
    }
    json signals = json::array();
    for (const SignalInfo& s : spec.signals) {
        signals.push_back(to_json(s));
    }
    return json{{"board", spec.name}, {"summary", spec.summary}, {"app", spec.app()}, {"options", options},
                {"can", can},         {"serial", spec.serial},   {"signals", signals},
                {"notes", spec.notes}};
}

ServeSchema serve_schema(const BoardSpec& spec) {
    ServeSchema schema{spec.app(), std::string(spec.name), {}, {}};
    for (const BoardCanPort& p : spec.can) {
        schema.ports.push_back({std::string(p.name), std::string(p.bus)});
    }
    for (const BoardOption& o : spec.options) {
        schema.device_keys.emplace_back(o.key);
    }
    schema.device_keys.insert(schema.device_keys.end(), {"symbols", "engine"});
    return schema;
}

HostedBoard::HostedBoard(const BoardSpec& spec, BoardSettings settings)
    : spec_(spec),
      settings_(with_defaults(spec, std::move(settings))),
      board_(make_board(spec_, settings_)),
      session_(board_->target()),
      can_(board_->target().ticks(1.0)),
      serial_(spec_.serial.size()) {
    for (size_t k = 0; k < spec_.can.size(); k++) {
        can_.add(std::string(spec_.can[k].name), board_->can_bus(k));
    }
}

double HostedBoard::seconds() const {
    return board_->target().seconds();
}

RunOutcome HostedBoard::run_until(double t_seconds) {
    const RunResult r = session_.run_until(t_seconds);
    board_->after_run();
    drain_serial();
    return RunOutcome{r.reason, r.t, r.where};
}

const std::vector<std::string>& HostedBoard::can_ports() const {
    return can_.names();
}

void HostedBoard::can_send(size_t port, const helpers::CanFrame& frame) {
    can_.send(port, frame, board_->target().now());
}

void HostedBoard::set_can_sink(size_t port, std::function<void(const helpers::CanFrame&, uint64_t sim_us)> sink) {
    can_.set_sink(port, std::move(sink));
}

uint32_t HostedBoard::can_bitrate(size_t port) const {
    return port < spec_.can.size() ? board_->can_status(port).bit_rate : 0;
}

nlohmann::json HostedBoard::info() const {
    json out{{"symbol_files", settings_.symbol_files()}, {"engine", engine_name(board_->engine())}};
    for (const BoardOption& option : spec_.options) {
        const std::string key(option.key);
        out[key] = settings_.value(key);
    }
    return out;
}

nlohmann::json HostedBoard::status() {
    const DebugTarget& target = board_->target();
    // One port's counters as they are, several with their ports, as a serve config binds them.
    json can = json::array();
    for (size_t k = 0; k < spec_.can.size(); k++) {
        const CanStatus s = board_->can_status(k);
        json port{{"bit_rate", s.bit_rate}, {"sent", s.sent}, {"received", s.received}};
        if (s.missed) {
            port["missed"] = *s.missed;
        }
        if (spec_.can.size() > 1) {
            port["port"] = spec_.can[k].name;
        }
        can.push_back(std::move(port));
    }
    if (can.size() == 1) {
        can = json(can.front());
    }
    json out{{"t", seconds()},
             {"pc", target.pc()},
             {"where", target.where(target.pc())},
             {"engine", engine_name(board_->engine())},
             {"allow_write", settings_.allow_write},
             {"can", can}};
    if (!spec_.serial.empty()) {
        drain_serial();
        json& bytes = out["serial_bytes"];
        for (size_t k = 0; k < serial_.size(); k++) {
            bytes[std::string(spec_.serial[k])] = serial_[k].total();
        }
    }
    out.update(board_->status());
    return out;
}

// ---------------------------------------------------------------------------------------------- agent methods

void HostedBoard::drain_serial() {
    for (size_t k = 0; k < serial_.size(); k++) {
        for (const uint8_t byte : board_->take_serial(k)) {
            serial_[k].push(byte);
        }
    }
}

size_t HostedBoard::serial_port(const json& params) const {
    const auto name = optional_string(params, "port");
    const auto it = name ? std::ranges::find(spec_.serial, *name) : spec_.serial.begin();
    if (it == spec_.serial.end()) {
        std::string known;
        for (const std::string_view n : spec_.serial) {
            known += (known.empty() ? "" : ", ") + std::string(n);
        }
        throw ControlError(ControlErrorReason::BadParams, "port: one of " + known);
    }
    return size_t(it - spec_.serial.begin());
}

void HostedBoard::add_serial_methods(ControlMethods& methods) {
    const std::string first(spec_.serial.front());
    methods.add(
        "serial", "{port=" + first + ", since=0}: the bytes a serial port sent from `since` (hex), and `next`",
        [this](const json& p) {
            const size_t port = serial_port(p);
            drain_serial();
            const std::vector<uint8_t> bytes = serial_[port].since(optional_unsigned(p, "since").value_or(0));
            return json{{"port", spec_.serial[port]},
                        {"data", helpers::toHex(std::span<const uint8_t>(bytes), {}, helpers::HexCase::kUpper)},
                        {"next", serial_[port].total()}};
        },
        agent_control::MethodKind::kReadOnly);
    methods.add("serial.send", "{port=" + first + ", data: hex string}: bytes into a serial port, at its baud rate",
                [this](const json& p) {
                    const size_t port = serial_port(p);
                    const auto data = helpers::fromHex(optional_string(p, "data").value_or(""));
                    if (!data || data->empty() || data->size() > kSerialSendLimit) {
                        throw ControlError(ControlErrorReason::BadParams, "data: 1 to 65536 bytes as hex");
                    }
                    board_->send_serial(port, *data);
                    return json{{"ok", true}, {"bytes", data->size()}};
                });
}

void HostedBoard::register_methods(agent_control::Dispatcher& dispatcher, const ServerHooks& hooks) {
    DebugMethodsOptions options;
    options.app = spec_.app();
    options.info = [this] { return info(); };
    options.status = [this] { return status(); };
    options.reset = [this] { board_->target().reset(); };
    options.allow_write = settings_.allow_write;
    register_debug_methods(dispatcher, session_, hooks, std::move(options));

    ControlMethods methods(dispatcher);
    methods.add("status", "time, pc, the engine, the CAN controllers, and what else the board counts",
                [this](const json&) { return status(); }, agent_control::MethodKind::kReadOnly);
    if (!spec_.signals.empty()) {
        methods.add("io", "every named signal of the board: value, unit, and the range of one that `set` can change",
                    [this](const json&) { return board_->target().signals().list(); },
                    agent_control::MethodKind::kReadOnly);
    }
    can_.add_methods(methods, [this] { return board_->target().now(); });
    if (!spec_.serial.empty()) {
        add_serial_methods(methods);
    }
    if (const Console* const console = board_->console()) {
        methods.add("console", "{lines=50}: the last lines it printed",
                    [console](const json& p) {
                        return json{{"lines", console->last(optional_unsigned(p, "lines").value_or(50))}};
                    },
                    agent_control::MethodKind::kReadOnly);
    }
    board_->add_methods(methods);
}

}  // namespace sim::common
