// The word that the core's bus moved last before a load: what a load gives from an address in the core's space that has
// no register. It is the data of the access just before, or the instruction word that was fetched last. Measured on a
// unit, with the sequences of instructions that the cases here name.
#pragma once

#include <cstdint>

namespace sim::mcore {

class Machine;

// For the load at `pc`; `otherwise` if the word fetched last is not memory.
uint32_t last_bus_word(const Machine& machine, uint32_t pc, uint32_t otherwise);

}  // namespace sim::mcore
