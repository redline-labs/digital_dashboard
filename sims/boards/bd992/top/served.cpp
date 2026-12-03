#include "bd992/top/served.h"

#include <algorithm>
#include <span>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "helpers/hex.h"
#include "host/control.h"
#include "host/debug/methods.h"

namespace sim::bd992 {

namespace {

constexpr size_t kConsoleLines = 200;

const char* engine_name(armv7::Engine e) {
    switch (e) {
        case armv7::Engine::Interpreter:
            return "interp";
        case armv7::Engine::Block:
            return "block";
        case armv7::Engine::Jit:
            return "jit";
    }
    return "?";
}

}  // namespace

const common::ServeSchema& bd992_serve_schema() {
    static const common::ServeSchema schema{
        "bd992_sim", "bd992", {{"CAN1", "can0"}, {"CAN2", ""}}, {"timg", "flash", "symbols", "engine", "forward"}};
    return schema;
}

std::optional<armv7::Engine> parse_engine(const std::string& name) {
    if (name == "interp" || name == "interpreter") {
        return armv7::Engine::Interpreter;
    }
    if (name == "block") {
        return armv7::Engine::Block;
    }
    if (name == "jit") {
        return armv7::Engine::Jit;
    }
    return std::nullopt;
}

const std::array<std::string, Bd992Served::kSerialPorts>& Bd992Served::serial_ports() {
    static const std::array<std::string, kSerialPorts> names{"uart0", "uart1", "pl.uart0", "pl.uart1", "pl.uart2"};
    return names;
}

Bd992Served::Bd992Served(Bd992Options options) : options_(std::move(options)) {
    BoardConfig cfg;
    cfg.engine = options_.engine;
    board_ = std::make_unique<Board>(cfg);
    if (options_.flash.empty()) {
        board_->install_file(options_.timg);
    } else {
        board_->open_flash_file(options_.flash, options_.timg);
    }
    common::Symbols symbols;
    for (const std::string& path : options_.symbols) {
        symbols.merge(common::Symbols::load_any(path));
    }
    target_ = std::make_unique<Bd992Target>(*board_, std::move(symbols));
    session_ = std::make_unique<common::DebugSession>(*target_);

    for (size_t k = 0; k < 2; ++k) {
        board_->soc.uart[k]->on_transmit = [this, k](uint8_t b) { serial_byte(k, b); };
    }
    for (size_t k = 0; k < kPlUarts; ++k) {
        board_->pl_uart[k]->on_transmit = [this, k](uint8_t b) { serial_byte(2 + k, b); };
    }
    // Ethernet: the MAC's cable goes to a gateway that leases it an address, and host ports reach it through that
    auto link = std::make_shared<host::net::Link>(gateway_, board_->soc.machine,
                                                  [this](std::span<const uint8_t> f) { return board_->soc.gem[0]->receive(f); });
    link_ = link.get();
    board_->soc.machine.add(link);
    board_->soc.gem[0]->on_transmit = [this](std::span<const uint8_t> f) { link_->from_mac(f); };
    forwarder_ = std::make_unique<host::net::Forwarder>(gateway_, options_.forwards);
    for (size_t k = 0; k < kCanPorts; ++k) {
        ports_[k].owner = this;
        ports_[k].index = k;
        board_->soc.can_bus[k].attach(ports_[k]);
    }
    const zynq7000::boot::Plan plan = board_->power_on();
    if (plan.error != zynq7000::boot::Error::None) {
        throw std::runtime_error("the BootROM refused the flash: " +
                                 std::string(zynq7000::boot::describe(plan.error)));
    }
}

void Bd992Served::serial_byte(size_t port, uint8_t b) {
    Serial& s = serial_[port];
    s.bytes.push_back(b);
    ++s.total;
    if (s.bytes.size() > kSerialLimit) {
        s.bytes.pop_front();
    }
    // printable lines also go to the console (and the log), prefixed with the port
    if (b == '\n') {
        if (!s.line.empty()) {
            SPDLOG_INFO("[bd992] {}: {}", serial_ports()[port], s.line);
            console_.push_back(serial_ports()[port] + ": " + s.line);
            if (console_.size() > kConsoleLines) {
                console_.pop_front();
            }
        }
        s.line.clear();
    } else if (b >= 0x20 && b < 0x7F) {
        s.line += char(b);
    }
}

std::pair<std::vector<uint8_t>, uint64_t> Bd992Served::serial_sent(size_t port, uint64_t since) const {
    const Serial& s = serial_[port];
    const uint64_t first = s.total - s.bytes.size();
    const uint64_t from = std::max(since, first);
    std::vector<uint8_t> out;
    if (from < s.total) {
        out.assign(s.bytes.begin() + std::ptrdiff_t(from - first), s.bytes.end());
    }
    return {out, s.total};
}

void Bd992Served::serial_receive(size_t port, const std::vector<uint8_t>& bytes) {
    if (port < 2) {
        board_->soc.uart[port]->receive(bytes);
    } else {
        board_->pl_uart[port - 2]->receive(bytes);
    }
}

void Bd992Served::log(size_t port, const common::CanFrame& frame, uint64_t now, bool from_receiver) {
    log_.push_back({now, port, frame, from_receiver});
    logged_total_++;
    if (log_.size() > kLogLimit) {
        log_.pop_front();
    }
}

double Bd992Served::seconds() const {
    return target_->seconds();
}

common::RunOutcome Bd992Served::run_until(double t_seconds) {
    const common::RunResult r = session_->run_until(t_seconds);
    forwarder_->poll(seconds());
    return common::RunOutcome{r.reason, r.t, r.where};
}

const std::vector<std::string>& Bd992Served::can_ports() const {
    static const std::vector<std::string> ports{"CAN1", "CAN2"};
    return ports;
}

void Bd992Served::can_send(size_t port, const helpers::CanFrame& frame) {
    if (port < kCanPorts) {
        const uint64_t now = board_->soc.machine.time();
        log(port, frame, now, false);
        board_->soc.can_bus[port].send(ports_[port], frame, now);
    }
}

void Bd992Served::set_can_sink(size_t port, std::function<void(const helpers::CanFrame&, uint64_t sim_us)> sink) {
    if (port < kCanPorts) {
        ports_[port].sink = std::move(sink);
    }
}

uint32_t Bd992Served::can_bitrate(size_t port) const {
    return port < kCanPorts ? board_->soc.can[port]->bit_rate() : 0;
}

nlohmann::json Bd992Served::status() {
    const armv7::Machine& m = board_->soc.machine;
    nlohmann::json can = nlohmann::json::array();
    for (size_t k = 0; k < kCanPorts; ++k) {
        can.push_back({{"port", can_ports()[k]},
                       {"bit_rate", board_->soc.can[k]->bit_rate()},
                       {"sent", board_->soc.can[k]->frames_sent()},
                       {"received", board_->soc.can[k]->frames_received()}});
    }
    nlohmann::json cores = nlohmann::json::array();
    for (unsigned c = 0; c < zynq7000::kCores; ++c) {
        const auto& core = board_->soc.machine.core(c);
        cores.push_back({{"pc", core.state.pc},
                         {"where", session_->debugger().where(core.state.pc)},
                         {"cpsr", core.state.cpsr},
                         {"waiting", core.waiting}});
    }
    nlohmann::json serial = nlohmann::json::object();
    for (size_t k = 0; k < kSerialPorts; ++k) {
        serial[serial_ports()[k]] = serial_[k].total;
    }
    return nlohmann::json{{"t", seconds()},
                          {"cores", cores},
                          {"selected_core", target_->selected()},
                          {"engine", engine_name(m.cfg.engine)},
                          {"pl_configured", board_->soc.devcfg->pl_configured()},
                          {"allow_write", options_.allow_write},
                          {"serial_bytes", serial},
                          {"can", can},
                          {"ethernet", ethernet_status()},
                          {"flash", {{"file", options_.flash}, {"error", board_->flash_file_error()}}}};
}

nlohmann::json Bd992Served::ethernet_status() const {
    nlohmann::json forwards = nlohmann::json::array();
    const std::vector<uint16_t> bound = forwarder_->bound_ports();
    for (size_t k = 0; k < bound.size(); ++k) {
        forwards.push_back({{"host_port", bound[k]}, {"device_port", options_.forwards[k].device_port}});
    }
    const auto& gem = *board_->soc.gem[0];
    const auto& c = gateway_.counts();
    return nlohmann::json{{"sent", gem.frames_sent()},
                          {"received", gem.frames_received()},
                          {"dropped", gem.frames_dropped()},
                          {"leased", gateway_.leased()},
                          {"address", "10.0.2.15"},
                          {"forwards", forwards},
                          {"connections", forwarder_->open_connections()},
                          {"established", gateway_.established()},
                          {"gateway", {{"offers", c.offers}, {"acks", c.acks}, {"malformed", c.malformed},
                                       {"ignored", c.ignored}, {"resets", c.resets}}}};
}

void Bd992Served::register_methods(agent_control::Dispatcher& dispatcher, const common::ServerHooks& hooks) {
    using json = nlohmann::json;
    using common::ControlError;
    using common::ControlErrorReason;

    common::DebugMethodsOptions options;
    options.app = "bd992_sim";
    options.info = [this] { return info(); };
    options.status = [this] { return status(); };
    options.reset = [this] { board_->power_on(); };
    options.allow_write = options_.allow_write;
    common::register_debug_methods(dispatcher, *session_, hooks, std::move(options));

    auto serial_port = [](const json& p) {
        const std::string name = p.value("port", "uart1");
        for (size_t k = 0; k < kSerialPorts; ++k) {
            if (serial_ports()[k] == name) {
                return k;
            }
        }
        throw ControlError(ControlErrorReason::BadParams, "port: uart0, uart1, pl.uart0, pl.uart1 or pl.uart2");
    };

    common::ControlMethods d(dispatcher);
    using agent_control::MethodKind;
    d.add("status", "time, both cores, the engine, the PL, bytes each serial port sent, the CAN controllers",
          [this](const json&) { return status(); }, MethodKind::kReadOnly);
    d.add("console", "{lines=50}: the last printable lines from every serial port, prefixed with the port",
          [this](const json& p) {
              const size_t n = std::min<size_t>(p.value("lines", size_t{50}), console_.size());
              json lines = json::array();
              for (size_t k = console_.size() - n; k < console_.size(); ++k) {
                  lines.push_back(console_[k]);
              }
              return json{{"lines", lines}};
          },
          MethodKind::kReadOnly);
    d.add("serial", "{port=uart1, since=0}: the bytes a serial port sent from `since` (hex), and `next`",
          [this, serial_port](const json& p) {
              const size_t port = serial_port(p);
              const auto [bytes, next] = serial_sent(port, common::optional_unsigned(p, "since").value_or(0));
              return json{{"port", serial_ports()[port]},
                          {"data", helpers::toHex(std::span<const uint8_t>(bytes), {}, helpers::HexCase::kUpper)},
                          {"next", next}};
          },
          MethodKind::kReadOnly);
    d.add("serial.send", "{port=uart1, data: hex string}: bytes onto a serial port's receive line, at its baud rate",
          [this, serial_port](const json& p) {
              const size_t port = serial_port(p);
              const auto data = helpers::fromHex(common::optional_string(p, "data").value_or(""));
              if (!data || data->empty()) {
                  throw ControlError(ControlErrorReason::BadParams, "data: bytes as hex");
              }
              serial_receive(port, *data);
              return json{{"ok", true}, {"bytes", data->size()}};
          });
    d.add("can.send", "{id, data: hex string, extended?, port=CAN1}: a frame onto a port's bus", [this](const json& p) {
        const std::string port_name = p.value("port", "CAN1");
        size_t port = kCanPorts;
        for (size_t k = 0; k < kCanPorts; ++k) {
            if (can_ports()[k] == port_name) {
                port = k;
            }
        }
        if (port == kCanPorts) {
            throw ControlError(ControlErrorReason::BadParams, "port: CAN1 or CAN2");
        }
        common::CanFrame f{};
        f.id = static_cast<uint32_t>(common::param_unsigned(p, "id"));
        f.isExtended = p.value("extended", f.id > 0x7FF);
        if (f.id > (f.isExtended ? 0x1FFFFFFFu : 0x7FFu)) {
            throw ControlError(ControlErrorReason::BadParams, "id: does not fit the identifier");
        }
        const auto data = helpers::fromHex(common::optional_string(p, "data").value_or(""));
        if (!data || data->size() > 8) {
            throw ControlError(ControlErrorReason::BadParams, "data: up to 8 bytes as hex");
        }
        f.len = static_cast<uint8_t>(data->size());
        std::copy(data->begin(), data->end(), f.data.begin());
        can_send(port, f);
        return json{{"ok", true}};
    });
    d.add("can.recv",
          "{since=0, limit=100, id?, port?}: logged frames (port, from_ecu, t, id, data) with their index",
          [this](const json& p) {
              const uint64_t since = common::optional_unsigned(p, "since").value_or(0);
              const uint64_t limit = common::optional_unsigned(p, "limit").value_or(100);
              const auto id = common::optional_unsigned(p, "id");
              const auto port = common::optional_string(p, "port");
              const uint64_t first = logged_total_ - log_.size();
              json frames = json::array();
              uint64_t index = first;
              for (const Logged& l : log_) {
                  if (index++ < since) {
                      continue;
                  }
                  if ((id && l.frame.id != *id) || (port && can_ports()[l.port] != *port)) {
                      continue;
                  }
                  if (frames.size() >= limit) {
                      break;
                  }
                  const uint8_t n = common::classic_payload_bytes(l.frame);
                  frames.push_back(json{{"index", index - 1},
                                        {"t", double(l.t) / double(kCoreHz)},
                                        {"port", can_ports()[l.port]},
                                        {"from_ecu", l.from_receiver},
                                        {"id", l.frame.id},
                                        {"extended", l.frame.isExtended},
                                        {"data", helpers::toHex(std::span<const uint8_t>(l.frame.data.data(), n), {},
                                                                helpers::HexCase::kUpper)}});
              }
              return json{{"next", logged_total_}, {"frames", frames}};
          },
          MethodKind::kReadOnly);
}

nlohmann::json Bd992Served::info() const {
    return nlohmann::json{
        {"timg", options_.timg}, {"flash", options_.flash}, {"symbol_files", options_.symbols},
        {"engine", engine_name(options_.engine)}};
}

}  // namespace sim::bd992
