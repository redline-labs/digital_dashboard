// One simulated PDM32 with what is wired to it: the board (GZ60 + firmware + flash images), the plant harness, the
// stimulus, an outside CAN node that decodes the data stream, the symbols and the DBC. `sim serve` drives one through
// top/spec.h; the scenario runner and the tests do too.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include "common/time.h"
#include "pdm32/board/pdm32.h"
#include "pdm32/config/image_set.h"
#include "pdm32/plant/loads.h"
#include "hc08/engines.h"
#include "dbc_parser/ast.h"
#include "pdm32/top/stimulus.h"
#include "common/debug/symbols.h"

namespace sim::pdm32 {

struct InstanceConfig {
    std::string firmware_path;  // S-records
    config::ImageSet images;
    hc08::CpuEngine engine = hc08::kDefaultCpuEngine;
    std::string symbols_path;  // default: firmware/pdm_v191.symbols.json in the repository
    std::string dbc_path;      // default: dbcs/motec/PDM_Generic_Output.dbc
    bool cop_enabled = true;
};

// The paths the defaults resolve to.
std::string default_symbols_path();
std::string default_dbc_path();

// A listener on the PDM's bus: acknowledges what the PDM sends, and keeps the latest value of every DBC signal in it.
class ExternalCanNode final : public common::CanNode {
   public:
    const dbc_parser::Database* dbc = nullptr;
    const common::CanNode* pdm = nullptr;  // whose frames those are: an agent may send the same identifiers

    bool receive(const common::CanFrame& frame, const common::CanNode& from, uint64_t now) override;

    uint64_t frames = 0;  // from the PDM

    struct Value {
        double value;
        uint64_t t;
    };
    std::map<std::string, Value> signals;
};

class Pdm32Target;

class Instance {
   public:
    explicit Instance(InstanceConfig config);
    ~Instance();
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;

    InstanceConfig cfg;
    Pdm32Board board;
    plant::Harness harness;
    std::shared_ptr<Stimulus> stimulus;
    ExternalCanNode can_node;
    common::Symbols symbols;
    std::string firmware_hash;
    dbc_parser::Database dbc;

    hc08::Machine& m() {
        return board.soc.m;
    }

    double seconds() {
        return m().seconds();
    }
    uint64_t ticks(double seconds) {
        return common::to_ticks(seconds, m().cfg.tick_hz);
    }

    // Power-on: RAM cleared to the pattern a cold GZ60 shows (zeros here), the boot stand-in's reset.
    void power_on();

    // Runs until `seconds` of sim time.
    hc08::Stop run_until_seconds(double seconds);

    // The PDM as the shared debugger sees it (pdm32/top/target.h).
    Pdm32Target& target() {
        return *target_;
    }

   private:
    std::unique_ptr<Pdm32Target> target_;
};

}  // namespace sim::pdm32
