// What is on the MC9S12P32's converter inputs on a RaceGrade TC8, found by putting voltages on them under a unit's own
// firmware and reading what it sent. No crystal: the part runs from its internal reference.
#pragma once

#include <cstddef>

namespace sim::racegrade_tc8 {

inline constexpr size_t kThermocouples = 8;  // AN0-AN7: the amplifiers, channel 1 first
inline constexpr size_t kBoardSensor = 8;    // AN8: a thermistor to ground
inline constexpr size_t kSupply = 9;         // AN9: the supply, divided
inline constexpr double kSupplyDivider = 11.0;

}  // namespace sim::racegrade_tc8
