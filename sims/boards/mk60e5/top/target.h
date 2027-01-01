// The unit as the shared debugger sees it: the M·CORE (mcore/target.h) and the signals (signals.h).
#pragma once

#include <utility>

#include "mcore/target.h"
#include "mk60e5/top/signals.h"
#include "mk60e5/top/unit.h"

namespace sim::mk60e5 {

class UnitTarget final : public mcore::Target {
   public:
    UnitTarget(Unit& unit, common::Symbols symbols)
        : Target(unit.ecu.machine(), std::move(symbols), "mk60e5"), unit_(unit) {
        set_signals(common::Signals(unit_, kSignals));
    }
    // The unit alone: the car drives on.
    void reset() override {
        unit_.ecu.power_cycle();
    }

   private:
    Unit& unit_;
};

}  // namespace sim::mk60e5
