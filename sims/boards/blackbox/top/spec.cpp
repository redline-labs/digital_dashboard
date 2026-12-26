#include "blackbox/top/spec.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "common/files.h"

namespace sim::blackbox {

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

BlackboxBoard::BlackboxBoard(const common::BoardSettings& settings)
    : eeprom_out_(settings.value("eeprom-out")),
      box_(make_blackbox({.dump = settings.value("dump"),
                          .eeprom = settings.value("eeprom"),
                          .engine = c166::parse_engine(settings.value("engine")).value_or(c166::kDefaultEngine)})),
      target_(*box_, common::load_symbols(settings.symbol_files())) {
}

std::string BlackboxBoard::engine() const {
    return std::string(c166::engine_name(box_->soc.m.cfg.engine));
}

void BlackboxBoard::add_timed(std::shared_ptr<common::Timed> device) {
    box_->m().add_timed(std::move(device));
}

common::CanBus& BlackboxBoard::can_bus(size_t) {
    return box_->can_bus;
}

common::CanStatus BlackboxBoard::can_status(size_t) const {
    const xc2300d::MultiCan& can = *box_->soc.can;
    return {can.bit_rate(0), can.frames_sent(0), can.frames_received(0), can.frames_missed(0)};
}

std::vector<uint8_t> BlackboxBoard::take_serial(size_t) {
    return box_->take_serial();
}

void BlackboxBoard::send_serial(size_t, std::span<const uint8_t> bytes) {
    box_->serial_send(bytes);
}

nlohmann::json BlackboxBoard::status() const {
    return {{"resets", box_->soc.m.reset_count()}, {"eeprom_writes", box_->eeprom_writes()}};
}

// `io` and `set` under the names they had before every board had those.
void BlackboxBoard::add_methods(common::ControlMethods& methods) {
    using common::json;
    methods.add("inputs", "what is on the analog and the PWM inputs, by name",
                [this](const json&) { return target_.signals().inputs(); }, agent_control::MethodKind::kReadOnly);
    methods.add("input.set", "{input: a name from `inputs`, value: volts, amperes, Hz or duty}: put a value on an input",
                [this](const json& p) {
                    const std::string name = common::optional_string(p, "input").value_or("");
                    const std::string error = target_.signals()
                                                  .write(name, p.value("value", json()))
                                                  .value_or("input: a name `inputs` lists");
                    if (!error.empty()) {
                        throw common::ControlError(common::ControlErrorReason::BadParams, error);
                    }
                    return target_.signals().inputs();
                });
}

void BlackboxBoard::finish() {
    if (eeprom_out_.empty()) {
        return;
    }
    std::ofstream out(eeprom_out_, std::ios::binary);
    std::ranges::copy(box_->eeprom(), std::ostreambuf_iterator<char>(out));
    out.close();
    if (!out) {
        throw std::runtime_error("cannot write " + eeprom_out_);
    }
    SPDLOG_INFO("the EEPROM is in {}", eeprom_out_);
}

}  // namespace sim::blackbox
