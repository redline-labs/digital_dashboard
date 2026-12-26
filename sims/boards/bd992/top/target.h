// The BD992 as the shared debugger sees it: the Zynq's two cores, one of them selected (armv7/target.h), and the board's
// signals (board/signals.h). A snapshot has the flash and the parts on the board too.
#pragma once

#include <any>

#include "armv7/target.h"
#include "bd992/board/bd992.h"

namespace sim::bd992 {

class Bd992Target final : public armv7::Target {
   public:
    Bd992Target(Board& board, common::Symbols symbols);

    void reset() override;
    std::any snapshot() override;
    void restore(const std::any& snapshot) override;

   private:
    Board& b_;
};

}  // namespace sim::bd992
