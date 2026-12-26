// The Black Box as the shared debugger sees it: the C166 (c166/target.h) and the board's signals (board/signals.h).
#pragma once

#include <utility>

#include "blackbox/board/blackbox.h"
#include "blackbox/board/signals.h"
#include "c166/target.h"

namespace sim::blackbox {

class BlackboxTarget final : public c166::Target {
   public:
    BlackboxTarget(Blackbox& box, common::Symbols symbols) : Target(box.soc.m, std::move(symbols), kBoard), b_(box) {
        set_signals(common::Signals(b_, kSignals));
    }
    void reset() override {
        b_.power_on();
    }

   private:
    Blackbox& b_;
};

}  // namespace sim::blackbox
