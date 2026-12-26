#include "blackbox/top/served.h"

#include <algorithm>
#include <span>
#include <stdexcept>

#include "common/files.h"
#include "helpers/hex.h"
#include "host/control.h"
#include "host/debug/methods.h"

namespace sim::blackbox {

namespace {
using json = nlohmann::json;
using common::ControlError;
using common::ControlErrorReason;
}  // namespace

const common::ServeSchema& serve_schema() {
    static const common::ServeSchema schema{
        "blackbox_sim", "blackbox", {{"CAN", "can0"}}, {"dump", "eeprom", "symbols", "engine"}};
    return schema;
}

std::unique_ptr<Blackbox> make_blackbox(const BlackboxOptions& options) {
    auto box = std::make_unique<Blackbox>(Config{.engine = options.engine});
    load_dump(*box, options.dump);
    if (!options.eeprom.empty()) {
        try {
            box->load_eeprom(common::read_file(options.eeprom));
        } catch (const std::invalid_argument& e) {
            throw std::runtime_error(options.eeprom + ": " + e.what());
        }
    }
    box->power_on();
    return box;
}

BlackboxServed::BlackboxServed(BlackboxOptions options) : options_(std::move(options)), box_(make_blackbox(options_)) {
    common::Symbols symbols;
    for (const std::string& path : options_.symbols) {
        symbols.merge(common::Symbols::load_any(path));
    }
    target_ = std::make_unique<BlackboxTarget>(*box_, std::move(symbols));
    common::load_source(*target_, options_.symbols);
    session_ = std::make_unique<common::DebugSession>(*target_);
    port_.owner = this;
    box_->can_bus.attach(port_);
}

bool BlackboxServed::PortNode::receive(const common::CanFrame& frame, const common::CanNode&, uint64_t now) {
    owner->log(frame, now, true);
    if (sink) {
        sink(frame, now * 1'000'000 / kClockHz);
    }
    return true;
}

void BlackboxServed::log(const common::CanFrame& frame, uint64_t now, bool from_box) {
    log_.push_back({now, frame, from_box});
    logged_total_++;
    if (log_.size() > kLogLimit) {
        log_.pop_front();
    }
}

void BlackboxServed::drain_serial() {
    for (const uint8_t byte : box_->take_serial()) {
        serial_.push_back(byte);
        serial_total_++;
        if (serial_.size() > kSerialLimit) {
            serial_.pop_front();
        }
    }
}

double BlackboxServed::seconds() const {
    return target_->seconds();
}

common::RunOutcome BlackboxServed::run_until(double t_seconds) {
    const common::RunResult r = session_->run_until(t_seconds);
    return common::RunOutcome{r.reason, r.t, r.where};
}

const std::vector<std::string>& BlackboxServed::can_ports() const {
    static const std::vector<std::string> ports{"CAN"};
    return ports;
}

void BlackboxServed::can_send(size_t port, const helpers::CanFrame& frame) {
    if (port == 0) {
        log(frame, box_->m().now(), false);
        box_->can_bus.send(port_, frame, box_->m().now());
    }
}

void BlackboxServed::set_can_sink(size_t port, std::function<void(const helpers::CanFrame&, uint64_t sim_us)> sink) {
    if (port == 0) {
        port_.sink = std::move(sink);
    }
}

uint32_t BlackboxServed::can_bitrate(size_t port) const {
    return port == 0 ? box_->soc.can->bit_rate(0) : 0;
}

json BlackboxServed::inputs() {
    json out = json::object();
    std::string error;
    const auto put = [&](const std::string& name) { out[name] = target_->read_device_name(name, error).value(); };
    for (const AnalogInput& input : kAnalogInputs) {
        put(std::string(input.name));
    }
    for (const char* name : {"gate[1].pwm.hz", "gate[1].pwm.duty", "gate[2].pwm.hz", "gate[2].pwm.duty"}) {
        put(name);
    }
    return out;
}

json BlackboxServed::status() {
    c166::Machine& m = box_->m();
    const xc2300d::MultiCan& can = *box_->soc.can;
    return json{{"t", seconds()},
                {"pc", target_->pc()},
                {"where", session_->debugger().where(target_->pc())},
                {"engine", c166::engine_name(m.cfg.engine)},
                {"resets", m.reset_count()},
                {"eeprom_writes", box_->eeprom_writes()},
                {"allow_write", options_.allow_write},
                {"can",
                 {{"bit_rate", can.bit_rate(0)},
                  {"sent", can.frames_sent(0)},
                  {"received", can.frames_received(0)},
                  {"missed", can.frames_missed(0)}}}};
}

void BlackboxServed::register_methods(agent_control::Dispatcher& dispatcher, const common::ServerHooks& hooks) {
    using agent_control::MethodKind;

    common::DebugMethodsOptions options;
    options.app = serve_schema().app;
    options.info = [this] { return info(); };
    options.status = [this] { return status(); };
    options.reset = [this] { box_->power_on(); };
    options.allow_write = options_.allow_write;
    common::register_debug_methods(dispatcher, *session_, hooks, std::move(options));

    common::ControlMethods d(dispatcher);
    d.add("status", "time, pc, resets, EEPROM writes, the CAN controller", [this](const json&) { return status(); },
          MethodKind::kReadOnly);

    // ------------------------------------------------------------------ the connector
    d.add("inputs", "what is on the analog and the PWM inputs, by name", [this](const json&) { return inputs(); },
          MethodKind::kReadOnly);
    d.add("input.set", "{input: a name from `inputs`, value: volts, amperes, Hz or duty}: put a value on an input",
          [this](const json& p) {
              const std::string name = common::optional_string(p, "input").value_or("");
              const auto error = target_->write_device_name(name, p.value("value", json()));
              if (!error) {
                  throw ControlError(ControlErrorReason::BadParams, "input: a name `inputs` lists");
              }
              if (!error->empty()) {
                  throw ControlError(ControlErrorReason::BadParams, *error);
              }
              return inputs();
          });

    // ------------------------------------------------------------------ the serial port
    d.add("serial", "{since=0}: the bytes the serial port sent from `since` (hex), and `next`", [this](const json& p) {
        drain_serial();
        const uint64_t first = serial_total_ - serial_.size();
        const uint64_t since = std::clamp(common::optional_unsigned(p, "since").value_or(0), first, serial_total_);
        const std::vector<uint8_t> bytes(serial_.begin() + ptrdiff_t(since - first), serial_.end());
        return json{{"data", helpers::toHex(std::span<const uint8_t>(bytes), {}, helpers::HexCase::kUpper)},
                    {"next", serial_total_}};
    }, MethodKind::kReadOnly);
    d.add("serial.send", "{data: hex string}: bytes into the serial port, at its baud rate", [this](const json& p) {
        const auto data = helpers::fromHex(common::optional_string(p, "data").value_or(""));
        if (!data || data->empty() || data->size() > 4096) {
            throw ControlError(ControlErrorReason::BadParams, "data: 1 to 4096 bytes as hex");
        }
        box_->serial_send(*data);
        return json{{"ok", true}, {"bytes", data->size()}};
    });

    // ------------------------------------------------------------------ CAN
    d.add("can.send", "{id, data: hex string, extended?}: a frame to the box", [this](const json& p) {
        common::CanFrame f{};
        f.id = uint32_t(std::min<uint64_t>(common::param_unsigned(p, "id"), UINT32_MAX));
        f.isExtended = p.value("extended", f.id > 0x7FF);
        if (f.id > (f.isExtended ? 0x1FFFFFFFu : 0x7FFu)) {
            throw ControlError(ControlErrorReason::BadParams, "id: does not fit the identifier");
        }
        const auto data = helpers::fromHex(common::optional_string(p, "data").value_or(""));
        if (!data || data->size() > 8) {
            throw ControlError(ControlErrorReason::BadParams, "data: up to 8 bytes as hex");
        }
        f.len = uint8_t(data->size());
        std::copy(data->begin(), data->end(), f.data.begin());
        can_send(0, f);
        return json{{"ok", true}};
    });
    d.add("can.recv", "{since=0, limit=100, id?}: logged frames (from_box, t, id, data) with their index",
          [this](const json& p) {
              const uint64_t since = common::optional_unsigned(p, "since").value_or(0);
              const uint64_t limit = common::optional_unsigned(p, "limit").value_or(100);
              const auto id = common::optional_unsigned(p, "id");
              json frames = json::array();
              uint64_t index = logged_total_ - log_.size();
              for (const Logged& l : log_) {
                  const uint64_t at = index++;
                  if (at < since || (id && l.frame.id != *id)) {
                      continue;
                  }
                  if (frames.size() >= limit) {
                      break;
                  }
                  const uint8_t n = common::classic_payload_bytes(l.frame);
                  frames.push_back(json{{"index", at},
                                        {"t", double(l.t) / double(kClockHz)},
                                        {"from_box", l.from_box},
                                        {"id", l.frame.id},
                                        {"extended", l.frame.isExtended},
                                        {"data", helpers::toHex(std::span<const uint8_t>(l.frame.data.data(), n), {},
                                                                helpers::HexCase::kUpper)}});
              }
              return json{{"next", logged_total_}, {"frames", frames}};
          }, MethodKind::kReadOnly);
}

json BlackboxServed::info() const {
    return json{{"dump", options_.dump},
                {"eeprom", options_.eeprom},
                {"symbol_files", options_.symbols},
                {"engine", c166::engine_name(options_.engine)}};
}

}  // namespace sim::blackbox
