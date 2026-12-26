// The keypad as the shared debugger sees it: the ATmega32C1 (atmega32c1/target.h) and the board's signals
// (board/signals.h).
#pragma once

#include <utility>

#include "atmega32c1/target.h"
#include "grayhill3k/board/keypad.h"
#include "grayhill3k/board/signals.h"

namespace sim::grayhill3k {

class KeypadTarget final : public atmega32c1::Target {
   public:
    KeypadTarget(Keypad& keypad, common::Symbols symbols) : Target(keypad.soc, std::move(symbols)), k_(keypad) {
        set_signals(common::Signals(k_, kSignals));
    }
    void reset() override {
        k_.power_on();
    }

   private:
    Keypad& k_;
};

}  // namespace sim::grayhill3k
