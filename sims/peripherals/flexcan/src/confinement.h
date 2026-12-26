// Fault confinement's numbers (CAN 2.0B; RM 22.3.3.5), and bit counts more than one file uses.
#pragma once

#include <cstdint>

namespace sim::peripherals::flexcan {

inline constexpr uint32_t kPassiveAt = 128;    // a counter at this: error passive
inline constexpr uint32_t kBusOffAbove = 255;  // TEC above this: bus off
inline constexpr uint32_t kRecCap = 127;       // REC above this counts no further
inline constexpr uint32_t kErrorStep = 8;      // a transmit error's

inline constexpr uint64_t kErrorFrameBits = 17;  // an error flag, its delimiter and the intermission
inline constexpr uint64_t kSuspendBits = 8;      // a passive transmitter's, after the intermission
// The recessive bits a module has to see before it takes part in the bus; bus-off recovery counts runs of as many.
inline constexpr uint64_t kIntegrationBits = 11;
inline constexpr uint64_t kRecoverySequences = 128;

constexpr bool is_passive(uint32_t tec, uint32_t rec) {
    return tec >= kPassiveAt || rec >= kPassiveAt;
}

}  // namespace sim::peripherals::flexcan
