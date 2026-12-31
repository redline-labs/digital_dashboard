// What was read off a unit, for the tests that run its firmware: kept outside the tree, and they skip without it.
#pragma once

#include "mctest/options.h"

namespace sim::racegrade_tc8::test {

inline const mctest::Option kFlash{"flash", "a raw image of a RaceGrade TC8's flash, $8000-$FFFF"};

}  // namespace sim::racegrade_tc8::test
