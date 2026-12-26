// An image built outside the tree, for the tests that run it; they skip without it.
#pragma once

#include "mctest/options.h"

namespace sim::m150::test {

inline const mctest::Option kImage{"image", "a raw M150 internal-flash image (kernel and application)"};

}  // namespace sim::m150::test
