#include "racegrade_tc8/top/spec.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <utility>

#include <spdlog/spdlog.h>

#include "common/files.h"

namespace sim::racegrade_tc8 {

std::unique_ptr<Tc8> make_tc8(const Tc8Options& options) {
    auto tc8 = std::make_unique<Tc8>(Config{.engine = options.engine});
    const auto with_file = [](const std::string& path, auto load) {
        try {
            load(common::read_file(path));
        } catch (const std::invalid_argument& e) {
            throw std::runtime_error(path + ": " + e.what());
        }
    };
    with_file(options.flash, [&](const std::vector<uint8_t>& image) { tc8->load_flash(image); });
    if (!options.dflash.empty()) {
        with_file(options.dflash, [&](const std::vector<uint8_t>& image) { tc8->load_dflash(image); });
    }
    tc8->power_on();
    return tc8;
}

Tc8Board::Tc8Board(const common::BoardSettings& settings)
    : flash_out_(settings.value("flash-out")),
      tc8_(make_tc8({.flash = settings.value("flash"),
                     .dflash = settings.value("dflash"),
                     .engine = settings.engine().value_or(hcs12::kDefaultCpuEngine)})),
      target_(*tc8_, common::load_symbols(settings.symbol_files())) {
}

common::Engine Tc8Board::engine() const {
    return tc8_->soc.m.cfg.engine;
}

void Tc8Board::add_timed(std::shared_ptr<common::Timed> device) {
    tc8_->m().add(std::move(device));
}

common::CanBus& Tc8Board::can_bus(size_t) {
    return tc8_->can_bus;
}

common::CanStatus Tc8Board::can_status(size_t) const {
    const mc9s12p::Mscan& can = *tc8_->soc.can;
    return {can.bit_rate(), can.frames_sent(), can.frames_received(), can.frames_missed()};
}

nlohmann::json Tc8Board::status() const {
    return {{"resets", tc8_->soc.m.reset_count()}, {"sectors_erased", tc8_->soc.flash->sectors_erased()}};
}

void Tc8Board::finish() {
    if (flash_out_.empty()) {
        return;
    }
    std::ofstream out(flash_out_, std::ios::binary);
    std::ranges::copy(tc8_->flash(), std::ostreambuf_iterator<char>(out));
    out.close();
    if (!out) {
        throw std::runtime_error("cannot write " + flash_out_);
    }
    SPDLOG_INFO("the flash is in {}", flash_out_);
}

}  // namespace sim::racegrade_tc8
