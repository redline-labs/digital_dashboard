// The page at 0xFF0000, which most likely configures the flash module. A unit answers at its first twelve bytes and
// gives a transfer error for the rest of the page (measured), the place of the MPC5554's shadow row included.
//
//   +0  0x0608  a configuration (not known). Software clears bit 5.
//   +6  0x4DA7  the chip's identification: the high byte is the family, 0x4D, 0x4E or 0x4F
//   +8  0       a control halfword (not known). Software writes 0.
#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include "sc560002/plain_page.h"

namespace sim::sc560002::flash_module {

inline constexpr std::array<uint8_t, 12> kAfterReset = {0x06, 0x08, 0, 0, 0, 0x88, 0x4D, 0xA7, 0, 0, 0, 0};
inline constexpr uint32_t kSize = uint32_t(kAfterReset.size());

inline std::shared_ptr<PlainPage> make() {
    auto page = std::make_shared<PlainPage>("ffpage", kSize);
    page->set_bytes(0, kAfterReset);
    return page;
}

}  // namespace sim::sc560002::flash_module
