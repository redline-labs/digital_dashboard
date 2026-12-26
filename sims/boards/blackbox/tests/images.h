// What was read off a unit, for the tests that run its firmware: kept outside the tree, and they skip without it.
#pragma once

#include "mctest/options.h"

namespace sim::blackbox::test {

inline const mctest::Option kDump{"dump", "the directory of a unit's flash dump (flash_C00000.bin and the others)"};

}  // namespace sim::blackbox::test
