// An AVR's memories in one address space, as the GNU tools have them in an ELF file, so that a firmware's own symbols
// work as they are. The debugger (target.h) and the decompiler (lift.h) use these.
//
//   0x000000  flash, in bytes     0x800000  data space: r0-r31, I/O, SRAM     0x810000  EEPROM
#pragma once

#include <cstdint>

namespace sim::avr {

inline constexpr uint32_t kDataBase = 0x80'0000;
inline constexpr uint32_t kEepromBase = 0x81'0000;

}  // namespace sim::avr
