// The PDM32 to the host (host/board.h): what it is called, what it needs, what it is wired to, and how to make one; and
// the agent methods for its connector and its decoded data stream.
#pragma once

#include <array>
#include <memory>

#include "host/board.h"
#include "pdm32/top/instance.h"
#include "pdm32/top/signals.h"
#include "pdm32/top/target.h"

namespace sim::pdm32 {

class Pdm32Simulated final : public common::Board {
   public:
    explicit Pdm32Simulated(const common::BoardSettings& settings);

    Instance& instance() {
        return *instance_;
    }

    common::DebugTarget& target() override {
        return instance_->target();
    }
    common::Engine engine() const override;
    void add_timed(std::shared_ptr<common::Timed> device) override;
    common::CanBus& can_bus(size_t port) override;
    common::CanStatus can_status(size_t port) const override;
    nlohmann::json status() const override;
    void add_methods(common::ControlMethods& methods) override;

   private:
    nlohmann::json outputs() const;
    nlohmann::json inputs() const;
    nlohmann::json set(const std::string& name, const nlohmann::json& value);

    std::unique_ptr<Instance> instance_;
};

inline constexpr auto kOptions = std::to_array<common::BoardOption>({
    {"firmware", "The PDM application image (S-records), PDM Manager's pdm.hex", true},
    {"scenario", "A scenario to set up the PDM's loads, inputs and configuration"},
});
inline constexpr auto kCanPorts = std::to_array<common::BoardCanPort>({{"CAN", "can0"}});
inline constexpr auto kSignalInfos = common::signal_infos(kSignals);

inline constexpr common::BoardSpec kSpec{
    .name = "pdm32",
    .summary = "A MoTeC PDM32 running its own firmware",
    .options = kOptions,
    .can = kCanPorts,
    .serial = {},
    .signals = kSignalInfos,
    .make = [](const common::BoardSettings& settings) -> std::unique_ptr<common::Board> {
        return std::make_unique<Pdm32Simulated>(settings);
    },
    .notes =
        "inputs, outputs and signals (its data stream, decoded) list what it does; input.set, load.set and battery.set "
        "change what is wired to it, as writing in[N].v, out[N].load and battery does. A scenario "
        "(sims/boards/pdm32/scenarios/) sets all of it up at the start.",
};
static_assert(common::board_is_sound(kSpec));

}  // namespace sim::pdm32
