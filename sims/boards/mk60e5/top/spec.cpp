#include "mk60e5/top/spec.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <utility>
#include <vector>

#include <spdlog/spdlog.h>

#include "common/files.h"
#include "mk60e5/board/eeprom_image.h"
#include "mk60e5/board/flash_file.h"

namespace sim::mk60e5 {

namespace {

constexpr double kFastestKmh = 300;

double speed_of(const std::string& text) {
    double speed = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), speed);
    if (error != std::errc{} || end != text.data() + text.size() || !(speed >= 0 && speed <= kFastestKmh)) {
        throw common::SettingsError("speed '" + text + "': not a number of km/h from 0 to 300");
    }
    return speed;
}

void stop_sending(Car& car, const std::string& list) {
    for (const std::string& name : common::split_paths(list)) {
        if (name == "all") {
            for (size_t k = 0; k < kNeighbourNames.size(); k++) {
                car.set_sending(Neighbour(k), false);
            }
            continue;
        }
        const auto found = std::ranges::find(kNeighbourNames, name);
        if (found == kNeighbourNames.end()) {
            std::string names;
            for (const std::string_view known : kNeighbourNames) {
                names += std::string(known) + ", ";
            }
            throw common::SettingsError("without '" + name + "': not one of " + names + "all");
        }
        car.set_sending(Neighbour(found - kNeighbourNames.begin()), false);
    }
}

std::vector<uint8_t> eeprom_cells(const std::string& path, std::span<const uint8_t> data_flash) {
    if (path.empty()) {
        return taught_eeprom(data_flash);
    }
    std::vector<uint8_t> cells = common::read_file(path);
    if (cells.size() != Eeprom::kSizeBytes) {
        throw std::runtime_error(path + ": not an image of the EEPROM, which is 2048 bytes");
    }
    return cells;
}

// An ELF has its own symbols, unless others are given.
common::Symbols symbols_of(const common::BoardSettings& settings) {
    std::vector<std::string> files = settings.symbol_files();
    if (files.empty() && is_elf_file(settings.value("image"))) {
        files.push_back(settings.value("image"));
    }
    return common::load_symbols(files);
}

}  // namespace

std::unique_ptr<Unit> make_unit(const common::BoardSettings& settings) {
    const double speed = speed_of(settings.value("speed").empty() ? "0" : settings.value("speed"));
    EcuConfig config;
    config.machine.engine = settings.engine().value_or(common::Engine::Jit);
    config.images = read_flash_file(settings.value("image"));
    config.boot_loader = has_boot_loader(config.images);
    config.eeprom = eeprom_cells(settings.value("eeprom"), config.images.data_flash);
    auto unit = std::make_unique<Unit>(std::move(config), CarConfig{.speed_kmh = speed});
    stop_sending(*unit->car, settings.value("without"));
    return unit;
}

Mk60e5Board::Mk60e5Board(const common::BoardSettings& settings)
    : eeprom_out_(settings.value("eeprom-out")), unit_(make_unit(settings)), target_(*unit_, symbols_of(settings)) {
}

common::Engine Mk60e5Board::engine() const {
    return unit_->ecu.machine().cfg.engine;
}

void Mk60e5Board::add_timed(std::shared_ptr<common::Timed> device) {
    unit_->ecu.machine().add(std::move(device));
}

common::CanBus& Mk60e5Board::can_bus(size_t port) {
    return unit_->ecu.soc.can_bus[port];
}

common::CanStatus Mk60e5Board::can_status(size_t port) const {
    const auto& can = unit_->ecu.soc.can[port]->controller();
    return {can.bit_rate(), can.frames_sent(), can.frames_received()};
}

nlohmann::json Mk60e5Board::status() const {
    Ecu& ecu = unit_->ecu;
    return {{"powered", ecu.machine().powered},
            {"monitor_enabled", ecu.monitor->enabled(ecu.machine().now())},
            {"relay_closed", ecu.valves->relay_closed()},
            {"eeprom_writes", ecu.eeprom->counts().cycles},
            {"car", {{"speed_kmh", unit_->car->speed_kmh()}, {"frames_sent", unit_->car->frames_sent()}}}};
}

void Mk60e5Board::finish() {
    if (eeprom_out_.empty()) {
        return;
    }
    Eeprom& eeprom = *unit_->ecu.eeprom;
    eeprom.settle(unit_->ecu.machine().now());
    std::ofstream out(eeprom_out_, std::ios::binary);
    std::ranges::copy(eeprom.cells(), std::ostreambuf_iterator<char>(out));
    out.close();
    if (!out) {
        throw std::runtime_error("cannot write " + eeprom_out_);
    }
    SPDLOG_INFO("the EEPROM is in {}", eeprom_out_);
}

}  // namespace sim::mk60e5
