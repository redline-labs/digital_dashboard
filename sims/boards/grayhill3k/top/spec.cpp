#include "grayhill3k/top/spec.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "common/files.h"
#include "common/snapshot_io.h"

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

std::unique_ptr<Keypad> make_keypad(const KeypadOptions& options) {
    const Wiring* const wiring = find_variant(options.variant);
    if (wiring == nullptr) {
        std::string names;
        for (const Wiring& w : kVariants) {
            names += (names.empty() ? "" : ", ") + std::string(w.name);
        }
        throw common::SettingsError("variant '" + options.variant + "': not one of " + names);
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

class KeypadBoard::Release final : public common::Timed {
   public:
    explicit Release(Panel& panel) : Timed("board.finger", common::Timing::Input), panel_(panel) {
        due_.fill(kNever);
    }
    void at(size_t key, uint64_t when) {
        due_[key] = when;
    }
    uint64_t next_event() const override {
        return *std::ranges::min_element(due_);
    }
    void sync(uint64_t now) override {
        for (size_t key = 0; key < due_.size(); key++) {
            if (due_[key] <= now) {
                due_[key] = kNever;
                panel_.set_key(key, false);
            }
        }
    }
    void save(std::vector<uint8_t>& out) const override {
        common::put_value(out, due_);
    }
    void load(const uint8_t*& in) override {
        common::get_value(in, due_);
    }

   private:
    Panel& panel_;
    std::array<uint64_t, kMaxKeys> due_{};
};

// ---------------------------------------------------------------------------------------------- the board

KeypadBoard::KeypadBoard(const common::BoardSettings& settings)
    : eeprom_out_(settings.value("eeprom-out")),
      keypad_(make_keypad({.flash = settings.value("flash"),
                           .eeprom = settings.value("eeprom"),
                           .variant = settings.value("variant"),
                           .engine = settings.engine().value_or(avr::kDefaultEngine)})),
      target_(*keypad_, common::load_symbols(settings.symbol_files())),
      release_(std::make_shared<Release>(*keypad_->panel)) {
    keypad_->m().add_timed(release_);
}

common::Engine KeypadBoard::engine() const {
    return keypad_->soc.m.cfg.engine;
}

void KeypadBoard::add_timed(std::shared_ptr<common::Timed> device) {
    keypad_->m().add_timed(std::move(device));
}

common::CanBus& KeypadBoard::can_bus(size_t) {
    return keypad_->can_bus;
}

common::CanStatus KeypadBoard::can_status(size_t) const {
    const atmega32c1::Can& can = *keypad_->soc.can;
    return {can.bit_rate(), can.frames_sent(), can.frames_received(), can.frames_missed()};
}

json KeypadBoard::status() const {
    return json{{"variant", keypad_->panel->wiring().name},
                {"resets", keypad_->soc.m.reset_count()},
                {"watchdog_resets", keypad_->soc.system->watchdog_resets()},
                {"eeprom_writes", keypad_->soc.eeprom->writes()}};
}

json KeypadBoard::keys() const {
    json pressed = json::array();
    const Panel& panel = *keypad_->panel;
    for (size_t key = 0; key < panel.wiring().keys; key++) {
        if (panel.key(key)) {
            pressed.push_back(key + 1);
        }
    }
    return json{{"keys", panel.wiring().keys}, {"pressed", pressed}};
}

json KeypadBoard::leds() const {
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

size_t KeypadBoard::key_param(const json& params) const {
    const uint64_t key = common::param_unsigned(params, "key");
    const size_t keys = keypad_->panel->wiring().keys;
    if (key < 1 || key > keys) {
        throw ControlError(ControlErrorReason::BadParams, "key: 1 to " + std::to_string(keys));
    }
    return key - 1;
}

void KeypadBoard::add_methods(common::ControlMethods& methods) {
    using agent_control::MethodKind;
    methods.add("keys", "how many keys there are and which are pressed", [this](const json&) { return keys(); },
          MethodKind::kReadOnly);
    methods.add("key.set", "{key: 1-N, pressed: bool}: hold a key down, or let go of it", [this](const json& p) {
        const size_t key = key_param(p);
        if (!p.contains("pressed") || !p["pressed"].is_boolean()) {
            throw ControlError(ControlErrorReason::BadParams, "pressed: true or false");
        }
        keypad_->panel->set_key(key, p["pressed"].get<bool>());
        release_->at(key, kNever);
        return keys();
    });
    methods.add("key.press", "{key: 1-N, seconds=0.1}: press a key and let go of it after that much simulated time",
          [this](const json& p) {
              const size_t key = key_param(p);
              const double seconds = common::optional_real(p, "seconds").value_or(0.1);
              if (!(seconds > 0) || seconds > 3600) {
                  throw ControlError(ControlErrorReason::BadParams, "seconds: more than 0, at most 3600");
              }
              keypad_->panel->set_key(key, true);
              release_->at(key, keypad_->m().now() + target_.ticks(seconds));
              return keys();
          });
    methods.add("leds", "each key's three indicators (the bits of CANopen object 0x6200), and both brightnesses, 0 to 1",
          [this](const json&) { return leds(); }, MethodKind::kReadOnly);
}

void KeypadBoard::finish() {
    if (eeprom_out_.empty()) {
        return;
    }
    std::ofstream out(eeprom_out_, std::ios::binary);
    std::ranges::copy(keypad_->soc.eeprom->contents(), std::ostreambuf_iterator<char>(out));
    out.close();
    if (!out) {
        throw std::runtime_error("cannot write " + eeprom_out_);
    }
    SPDLOG_INFO("the EEPROM is in {}", eeprom_out_);
}

}  // namespace sim::grayhill3k
