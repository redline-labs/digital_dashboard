// The PDM as the shared debugger sees it: the CPU08 and its devices' registers (hc08/target.h), snapshots of the whole
// instance, and names beside the PDM's signals (top/signals.h):
//
//   can:SIGNAL  can_age:SIGNAL   the latest decoded value of a DBC signal from the PDM's stream; its age in seconds
//
// in[N].v can also be set to "open", and out[N].load to "open", "short" or "lamp:R".
#pragma once

#include <any>
#include <optional>
#include <string>

#include "hc08/target.h"
#include "pdm32/top/instance.h"

namespace sim::pdm32 {

class Pdm32Target final : public hc08::Target {
   public:
    explicit Pdm32Target(Instance& instance);

    void reset() override;
    std::any snapshot() override;
    void restore(const std::any& snapshot) override;

    const common::Symbols& symbols() const override {
        return in_.symbols;
    }
    std::string firmware() const override {
        return in_.firmware_hash;
    }
    std::optional<double> read_device_name(const std::string& name, std::string& error) override;
    std::optional<std::string> write_device_name(const std::string& name, const nlohmann::json& value) override;

   private:
    Instance& in_;
};

}  // namespace sim::pdm32
