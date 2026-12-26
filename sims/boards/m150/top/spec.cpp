#include "m150/top/spec.h"

#include <stdexcept>

namespace sim::m150 {

M150Board::M150Board(const common::BoardSettings& settings)
    : board_(std::make_unique<m150::Board>(
          e200::MachineConfig{.engine = settings.engine().value_or(common::Engine::Jit)})),
      target_(*board_, common::load_symbols(settings.symbol_files())) {
    const std::string image = settings.value("image");
    board_->load_flash_file(image);
    board_->soc.esci_a->on_byte = [this](uint8_t byte) { console_.put("", byte); };
    if (!board_->power_on()) {
        throw std::runtime_error(image + ": no reset configuration at the start of flash");
    }
}

common::Engine M150Board::engine() const {
    return board_->m.cfg.engine;
}

void M150Board::add_timed(std::shared_ptr<common::Timed> device) {
    board_->m.add(std::move(device));
}

common::CanBus& M150Board::can_bus(size_t port) {
    return board_->soc.can_bus[port];
}

common::CanStatus M150Board::can_status(size_t port) const {
    const auto& can = *board_->soc.can[port];
    return {can.bit_rate(), can.frames_sent(), can.frames_received()};
}

nlohmann::json M150Board::status() const {
    const e200::Machine& m = board_->m;
    nlohmann::json out{{"msr", m.state.msr}, {"waiting", m.waiting()}, {"interrupts", m.stats().interrupts}};
    if (const auto* js = m.jit_stats()) {
        out["jit"] = {{"translated", js->translated},
                      {"blocks_run", js->blocks_run},
                      {"interpreted", js->interpreted},
                      {"resets", js->resets}};
    }
    return out;
}

}  // namespace sim::m150
