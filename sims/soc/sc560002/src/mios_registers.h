// The MIOS's registers and their bits, by the names that the MPC565's manual has for them (chapter 17). A submodule's
// number is its offset / 8.
#pragma once

#include <cstdint>

namespace sim::sc560002::mios {

inline constexpr uint32_t kRegistersEnd = 0x400;

// Submodule 0, a counter.
inline constexpr uint32_t kMmcsm0Cnt = 0x000;  // a word
inline constexpr uint32_t kMmcsm0Scr = 0x00E;
// Captures. A data register is a word.
inline constexpr uint32_t kMdasm4Data = 0x020;
inline constexpr uint32_t kMdasm4Scr = 0x02E;
inline constexpr uint32_t kMdasm8Data = 0x040;
inline constexpr uint32_t kMdasm8Scr = 0x04E;
inline constexpr uint32_t kMdasm12Scr = 0x06E;
inline constexpr uint32_t kMdasm16Data = 0x080;
inline constexpr uint32_t kMdasm16Scr = 0x08E;
inline constexpr uint32_t kMdasm18Data = 0x090;
inline constexpr uint32_t kMdasm18Scr = 0x09E;
inline constexpr uint32_t kMdasm20Scr = 0x0AE;
inline constexpr uint32_t kMdasm24Scr = 0x0C6;
// Compares with the counter of submodule 0.
inline constexpr uint32_t kMdasm32Data = 0x100;
inline constexpr uint32_t kMdasm32Scr = 0x106;
inline constexpr uint32_t kMdasm34Data = 0x110;
inline constexpr uint32_t kMdasm34Scr = 0x116;
// Submodule 44, a counter of 16 bits, and the compare with it.
inline constexpr uint32_t kMmcsm44Cnt = 0x160;
inline constexpr uint32_t kMmcsm44Ml = 0x162;
inline constexpr uint32_t kMmcsm44Scrd = 0x164;  // the SCR once more
inline constexpr uint32_t kMmcsm44Scr = 0x166;
inline constexpr uint32_t kMdasm46Ar = 0x170;
inline constexpr uint32_t kMdasm46Scrd = 0x174;
inline constexpr uint32_t kMdasm46Scr = 0x176;

inline constexpr uint32_t kMcr = 0x206;
inline constexpr uint32_t kMcpsmScr = 0x216;
inline constexpr uint32_t kUnit220Word2 = 0x228;  // of a unit that the MPC565 does not have

// Three groups of flags, for 16 submodules each.
inline constexpr uint32_t kMirsm = 0x300;
inline constexpr uint32_t kMirsmStride = 0x40;
inline constexpr uint32_t kMirsmSr = 0;
inline constexpr uint32_t kMirsmEr = 4;
inline constexpr uint32_t kMirsmRpr = 6;
inline constexpr uint32_t kMirsmSize = 8;

namespace mcr {
inline constexpr uint16_t kStop = 0x8000;
inline constexpr uint16_t kReset = 0x1000;
inline constexpr uint16_t kSupervisor = 0x0080;
}  // namespace mcr

// The prescaler of both counters.
namespace mcpsm {
inline constexpr uint16_t kEnable = 0x8000;  // PREN
inline constexpr uint16_t kFreezeEnable = 0x4000;
inline constexpr uint16_t kDivide = 0x000F;  // PSL
}  // namespace mcpsm

namespace mmcsm {
inline constexpr uint16_t kFreezeEnable = 0x2000;
inline constexpr uint16_t kLoadEdges = 0x1800;  // EDGN, EDGP
inline constexpr uint16_t kClock = 0x0600;      // CLS
inline constexpr unsigned kClockShift = 9;
inline constexpr uint16_t kClockNone = 0x0000;
inline constexpr uint16_t kClockPrescaler = 0x0600;
inline constexpr uint16_t kPrescale = 0x00FF;  // CP
}  // namespace mmcsm

namespace mdasm {
inline constexpr uint16_t kPin = 0x8000;
inline constexpr uint16_t kWiredOr = 0x4000;
inline constexpr uint16_t kFreezeEnable = 0x2000;
inline constexpr uint16_t kEdgeHigh = 0x1000;  // of the captures; not in the MPC565
inline constexpr uint16_t kPolarity = 0x0800;  // EDPOL
inline constexpr uint16_t kForceA = 0x0400;
inline constexpr uint16_t kForceB = 0x0200;
inline constexpr uint16_t kBus = 0x0060;  // BSL
inline constexpr unsigned kBusShift = 5;
inline constexpr uint16_t kMode = 0x000F;
// The modes of a capture on its own.
inline constexpr uint16_t kModeDisabled = 0;
inline constexpr uint16_t kModePeriod = 2;   // IPM
inline constexpr uint16_t kModeCapture = 3;  // IC
// The mode of a pair of captures, in its B unit's register.
inline constexpr uint16_t kPairMode = 0x0007;
inline constexpr uint16_t kPairOff = 0;
inline constexpr uint16_t kPairSingle = 6;
inline constexpr uint16_t kPairBoth = 7;
}  // namespace mdasm

}  // namespace sim::sc560002::mios
