// The M150 as the shared debugger sees it: the e200 (e200/target.h), symbols from the image's ELF files, and the board's
// signals (board/signals.h).
#pragma once

#include <string>
#include <utility>

#include "e200/target.h"
#include "m150/board/m150.h"
#include "m150/board/signals.h"

namespace sim::m150 {

class M150Target final : public e200::Target {
   public:
    M150Target(Board& board, common::Symbols symbols) : Target(board.m, std::move(symbols)), b_(board) {
        set_signals(common::Signals(b_, kSignals));
    }
    // (asked for when a debugger attaches; the flash is loaded after the target is made)
    std::string firmware() const override {
        return b_.firmware_hash();
    }
    void reset() override {
        b_.power_on();
    }

   private:
    Board& b_;
};

}  // namespace sim::m150
