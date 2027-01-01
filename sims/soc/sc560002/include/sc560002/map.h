// The SC560002's memory map and interrupt sources. Its peripherals sit one to a 64 KB page. No manual of the part is
// public: what its firmware does and what a unit answered are the sources.
#pragma once

#include <array>
#include <cstdint>

#include "common/soc_map.h"

namespace sim::sc560002 {

namespace map {
inline constexpr uint32_t kFlash = 0, kFlashSize = 0x180000;
inline constexpr uint32_t kRam = 0x400000, kRamSize = 0xC000;
// what the self-test of the flash's error logic reads
inline constexpr uint32_t kTestWords = 0x2800, kTestWordsSize = 0x1000;
inline constexpr uint32_t kErrorFlagsD5 = 0xD50000, kMisr = 0xD50200;
inline constexpr uint32_t kMiosD8 = 0xD80000, kMiosF8 = 0xF80000;
inline constexpr uint32_t kEdgePort = 0xD90000;
inline constexpr uint32_t kQspi = 0xDB0000;
inline constexpr uint32_t kPll = 0xDC0000;
inline constexpr uint32_t kCan0 = 0xDD0000, kCan1 = 0xFA0000;
inline constexpr uint32_t kPorts = 0xDE0000;
inline constexpr uint32_t kDataFlash = 0xDF0000;
inline constexpr uint32_t kErrorInjection = 0xE00000;
inline constexpr uint32_t kIntc = 0xE10000;
inline constexpr uint32_t kErrorFlagsF5 = 0xF50000;
inline constexpr uint32_t kFlashController = 0xF60000;
inline constexpr uint32_t kReset = 0xFB0000;
inline constexpr uint32_t kSci = 0xFC0000;
inline constexpr uint32_t kFlashModule = 0xFF0000;
inline constexpr uint32_t kPage = 0x10000;
}  // namespace map

}  // namespace sim::sc560002
