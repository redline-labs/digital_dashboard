#include "grayhill3k/top/served.h"

#include <algorithm>
#include <span>
#include <stdexcept>

#include "common/files.h"
#include "common/snapshot_io.h"
#include "helpers/hex.h"
#include "host/control.h"
#include "host/debug/methods.h"

namespace sim::grayhill3k {

namespace {

using json = nlohmann::json;
using common::ControlError;
using common::ControlErrorReason;

template <class Load>
void with_file(const std::string& path, Load load) {
    const std::vector<uint8_t> image = common::read_file(path);
    if (image.empty()) {
        throw std::runtime_error(path + ": empty");
    }
    if (image.front() == ':' || (image.size() > 4 && image[0] == 0x7F && image[1] == 'E')) {
        throw std::runtime_error(path + ": an Intel HEX or ELF file, not a raw image");
    }
    try {
        load(image);
    } catch (const std::invalid_argument& e) {
        throw std::runtime_error(path + ": " + e.what());
    }
}

}  // namespace

const common::ServeSchema& serve_schema() {
    static const common::ServeSchema schema{
        "grayhill3k_sim", "grayhill3k", {{"CAN", "can0"}}, {"flash", "eeprom", "variant", "symbols", "engine"}};
    return schema;
}

std::unique_ptr<Keypad> make_keypad(const KeypadOptions& options) {
    const Wiring* const wiring = find_variant(options.variant);
    if (wiring == nullptr) {
        std::string names;
        for (const Wiring& w : kVariants) {
            names += (names.empty() ? "" : ", ") + std::string(w.name);
        }
        throw std::runtime_error("variant '" + options.variant + "': not one of " + names);
    }
    auto keypad = std::make_unique<Keypad>(KeypadConfig{.wiring = wiring, .engine = options.engine});
    with_file(options.flash, [&](const std::vector<uint8_t>& image) { keypad->load_flash(image); });
    if (!options.eeprom.empty()) {
        with_file(options.eeprom, [&](const std::vector<uint8_t>& image) { keypad->load_eeprom(image); });
    }
    keypad->power_on();
    return keypad;
}

// ---------------------------------------------------------------------------------------------- a key let go of

uint64_t KeypadServed::Release::next_event() const {
    return *std::ranges::min_element(due_);
}

void KeypadServed::Release::sync(uint64_t now) {
    for (size_t key = 0; key < due_.size(); key++) {
        if (due_[key] <= now) {
            due_[key] = kNever;
            panel_.set_key(key, false);
        }
    }
}

void KeypadServed::Release::save(std::vector<uint8_t>& out) const {
    common::put_value(out, due_);
}

void KeypadServed::Release::load(const uint8_t*& in) {
    common::get_value(in, due_);
}

// ---------------------------------------------------------------------------------------------- the served board

KeypadServed::KeypadServed(KeypadOptions options) : options_(std::move(options)), keypad_(make_keypad(options_)) {
    release_ = std::make_shared<Release>(*keypad_->panel);
    keypad_->m().add_timed(release_);
    common::Symbols symbols;
    for (const std::string& path : options_.symbols) {
        symbols.merge(common::Symbols::load_any(path));
    }
    target_ = std::make_unique<KeypadTarget>(*keypad_, std::move(symbols));
    session_ = std::make_unique<common::DebugSession>(*target_);
    port_.owner = this;
    keypad_->can_bus.attach(port_);
}

bool KeypadServed::PortNode::receive(const common::CanFrame& frame, const common::CanNode&, uint64_t now) {
    owner->log(frame, now, true);
    if (sink) {
        sink(frame, now * 1'000'000 / kClockHz);
    }
    return true;
}

void KeypadServed::log(const common::CanFrame& frame, uint64_t now, bool from_keypad) {
    log_.push_back({now, frame, from_keypad});
    logged_total_++;
    if (log_.size() > kLogLimit) {
        log_.pop_front();
    }
}

double KeypadServed::seconds() const {
    return target_->seconds();
}

common::RunOutcome KeypadServed::run_until(double t_seconds) {
    const common::RunResult r = session_->run_until(t_seconds);
    return common::RunOutcome{r.reason, r.t, r.where};
}

const std::vector<std::string>& KeypadServed::can_ports() const {
    static const std::vector<std::string> ports{"CAN"};
    return ports;
}

void KeypadServed::can_send(size_t port, const helpers::CanFrame& frame) {
    if (port == 0) {
        log(frame, keypad_->m().now(), false);
        keypad_->can_bus.send(port_, frame, keypad_->m().now());
    }
}

void KeypadServed::set_can_sink(size_t port, std::function<void(const helpers::CanFrame&, uint64_t sim_us)> sink) {
    if (port == 0) {
        port_.sink = std::move(sink);
    }
}

uint32_t KeypadServed::can_bitrate(size_t port) const {
    return port == 0 ? keypad_->soc.can->bit_rate() : 0;
}

json KeypadServed::keys() const {
    json pressed = json::array();
    const Panel& panel = *keypad_->panel;
    for (size_t key = 0; key < panel.wiring().keys; key++) {
        if (panel.key(key)) {
            pressed.push_back(key + 1);
        }
    }
    return json{{"keys", panel.wiring().keys}, {"pressed", pressed}};
}

json KeypadServed::leds() const {
    const Panel& panel = *keypad_->panel;
    json indicators = json::array();
    for (size_t key = 0; key < panel.wiring().keys; key++) {
        json lit = json::array();
        for (size_t k = 0; k < kIndicatorsPerKey; k++) {
            lit.push_back(panel.lit(key, k));
        }
        indicators.push_back({{"key", key + 1}, {"lit", lit}});
    }
    return json{{"indicators", indicators},
                {"indicator_brightness", panel.indicator_brightness()},
                {"backlight", panel.backlight()}};
}

json KeypadServed::status() {
    avr::Machine& m = keypad_->m();
    const atmega32c1::Can& can = *keypad_->soc.can;
    return json{{"t", seconds()},
                {"pc", target_->pc()},
                {"where", session_->debugger().where(target_->pc())},
                {"variant", keypad_->panel->wiring().name},
                {"engine", avr::engine_name(m.cfg.engine)},
                {"resets", m.reset_count()},
                {"watchdog_resets", keypad_->soc.system->watchdog_resets()},
                {"eeprom_writes", keypad_->soc.eeprom->writes()},
                {"allow_write", options_.allow_write},
                {"can",
                 {{"bit_rate", can.bit_rate()},
                  {"sent", can.frames_sent()},
                  {"received", can.frames_received()},
                  {"missed", can.frames_missed()}}}};
}

size_t KeypadServed::key_param(const json& params) const {
    const uint64_t key = common::param_unsigned(params, "key");
    const size_t keys = keypad_->panel->wiring().keys;
    if (key < 1 || key > keys) {
        throw ControlError(ControlErrorReason::BadParams, "key: 1 to " + std::to_string(keys));
    }
    return key - 1;
}

void KeypadServed::register_methods(agent_control::Dispatcher& dispatcher, const common::ServerHooks& hooks) {
    using agent_control::MethodKind;

    common::DebugMethodsOptions options;
    options.app = serve_schema().app;
    options.info = [this] { return info(); };
    options.status = [this] { return status(); };
    options.reset = [this] { keypad_->power_on(); };
    options.allow_write = options_.allow_write;
    common::register_debug_methods(dispatcher, *session_, hooks, std::move(options));

    common::ControlMethods d(dispatcher);
    d.add("status", "time, pc, the variant, resets, the CAN controller", [this](const json&) { return status(); },
          MethodKind::kReadOnly);

    // ------------------------------------------------------------------ the front panel
    d.add("keys", "how many keys there are and which are pressed", [this](const json&) { return keys(); },
          MethodKind::kReadOnly);
    d.add("key.set", "{key: 1-N, pressed: bool}: hold a key down, or let go of it", [this](const json& p) {
        const size_t key = key_param(p);
        if (!p.contains("pressed") || !p["pressed"].is_boolean()) {
            throw ControlError(ControlErrorReason::BadParams, "pressed: true or false");
        }
        keypad_->panel->set_key(key, p["pressed"].get<bool>());
        release_->at(key, kNever);
        return keys();
    });
    d.add("key.press", "{key: 1-N, seconds=0.1}: press a key and let go of it after that much simulated time",
          [this](const json& p) {
              const size_t key = key_param(p);
              const double seconds = common::optional_real(p, "seconds").value_or(0.1);
              if (!(seconds > 0) || seconds > 3600) {
                  throw ControlError(ControlErrorReason::BadParams, "seconds: more than 0, at most 3600");
              }
              keypad_->panel->set_key(key, true);
              release_->at(key, keypad_->m().now() + target_->ticks(seconds));
              return keys();
          });
    d.add("leds", "each key's three indicators (the bits of CANopen object 0x6200), and both brightnesses, 0 to 1",
          [this](const json&) { return leds(); }, MethodKind::kReadOnly);

    // ------------------------------------------------------------------ CAN
    d.add("can.send", "{id, data: hex string, extended?}: a frame to the keypad", [this](const json& p) {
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
    d.add("can.recv", "{since=0, limit=100, id?}: logged frames (from_keypad, t, id, data) with their index",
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
                                        {"from_keypad", l.from_keypad},
                                        {"id", l.frame.id},
                                        {"extended", l.frame.isExtended},
                                        {"data", helpers::toHex(std::span<const uint8_t>(l.frame.data.data(), n), {},
                                                                helpers::HexCase::kUpper)}});
              }
              return json{{"next", logged_total_}, {"frames", frames}};
          }, MethodKind::kReadOnly);
}

json KeypadServed::info() const {
    return json{{"flash", options_.flash},
                {"eeprom", options_.eeprom},
                {"variant", options_.variant},
                {"symbol_files", options_.symbols},
                {"engine", avr::engine_name(options_.engine)}};
}

}  // namespace sim::grayhill3k
