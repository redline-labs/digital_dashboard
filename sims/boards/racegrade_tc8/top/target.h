// The TC8 as the shared debugger sees it: the CPU12 (hcs12/target.h) and the board's signals (board/signals.h).
#pragma once

#include <utility>

#include "hcs12/target.h"
#include "racegrade_tc8/board/signals.h"
#include "racegrade_tc8/board/tc8.h"

namespace sim::racegrade_tc8 {

class Tc8Target final : public hcs12::Target {
   public:
    // the end of the RAM, and the flash
    Tc8Target(Tc8& tc8, common::Symbols symbols)
        : Target(tc8.m(), std::move(symbols), {.stack_top = 0x4000, .code_start = 0x8000},
                 {.board = "racegrade_tc8", .firmware = hcs12::firmware_hash(code_of(tc8))}),
          tc8_(tc8) {
        set_signals(common::Signals(tc8_, kSignals));
    }
    void reset() override {
        tc8_.power_on();
    }

   private:
    Tc8& tc8_;
};

}  // namespace sim::racegrade_tc8
