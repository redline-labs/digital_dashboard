// What the tests that run a unit's firmware need: kept outside the tree, and they skip without it.
#pragma once

#include "mctest/options.h"

namespace sim::mk60e5::test {

inline const mctest::Option kImage{"image", "the flash of an MK60E5: a .0pa, an ELF or a raw image"};

}  // namespace sim::mk60e5::test
