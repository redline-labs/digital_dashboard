// What was read off a keypad, for the tests that run its firmware: kept outside the tree, and they skip without it.
#pragma once

#include "mctest/options.h"

namespace sim::grayhill3k::test {

inline const mctest::Option kFlash{"flash", "a raw image of a 15-key keypad's flash"};
inline const mctest::Option kEeprom{"eeprom", "a raw image of the same keypad's EEPROM"};

}  // namespace sim::grayhill3k::test
