// The vendor's firmware, for the tests that run it: kept outside the tree, and they skip without it.
#pragma once

#include "mctest/options.h"

namespace sim::bd992::test {

inline const mctest::Option kTimg{"timg", "a BD992 .timg"};

}  // namespace sim::bd992::test
