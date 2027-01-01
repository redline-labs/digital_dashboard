// The SC560002's registers by address, for a decompiler: the devices' own tables (mcore::DeviceRegister) put together,
// each name with its module's before it. Long rows, a queue's RAM or the MPU's regions, are left out.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "flexcan/registers.h"
#include "mcore/cache.h"
#include "mcore/device.h"
#include "mcore/mpu.h"
#include "sc560002/edge_port.h"
#include "sc560002/error_logic.h"
#include "sc560002/flash_controller.h"
#include "sc560002/intc.h"
#include "sc560002/map.h"
#include "sc560002/mios.h"
#include "sc560002/misr.h"
#include "sc560002/pll.h"
#include "sc560002/ports.h"
#include "sc560002/qspi.h"
#include "sc560002/reset_controller.h"
#include "sc560002/sci.h"

namespace sim::sc560002 {

struct NamedRegister {
    std::array<char, 32> text{};
    uint32_t address = 0;
    uint8_t bytes = 0;

    constexpr std::string_view name() const {
        return {text.data(), size_t(std::ranges::find(text, '\0') - text.begin())};
    }
};

namespace detail {

inline constexpr uint16_t kLongestRow = 8;

// Calls `take(prefix, base, register)` for every one.
template <class Take>
constexpr void for_each_module_register(Take take) {
    const auto module = [&take](std::string_view prefix, uint32_t base, const auto& registers) {
        for (const mcore::DeviceRegister& r : registers) {
            take(prefix, base, r);
        }
    };
    module("PLL_", map::kPll, Pll::kRegisters);
    module("RESET_", map::kReset, ResetController::kRegisters);
    module("INTC_", map::kIntc, Intc::kRegisters);
    module("MIOS_D8_", map::kMiosD8, Mios::kRegisters);
    module("MIOS_F8_", map::kMiosF8, Mios::kRegisters);
    module("", map::kPorts, Ports::kRegisters);
    module("", map::kEdgePort, EdgePort::kRegisters);
    module("", map::kSci, Sci::kRegisters);
    module("QSPI_", map::kQspi, Qspi::kRegisters);
    module("FLASH_", map::kFlashController, FlashController::kRegisters);
    module("ERRORS_D5_", map::kErrorFlagsD5, ErrFlags::kRegisters);
    module("ERRORS_F5_", map::kErrorFlagsF5, ErrFlags::kRegisters);
    module("MISR_", map::kMisr, Misr::kRegisters);
    module("MPU_", mcore::Mpu::kBase, mcore::Mpu::kRegisters);
    module("CACHE_", mcore::CacheController::kBase, mcore::CacheController::kRegisters);
    for (const auto& [prefix, base] : {std::pair(std::string_view("CAN0_"), map::kCan0), {"CAN1_", map::kCan1}}) {
        for (const peripherals::flexcan::Register& r : peripherals::flexcan::kRegisters) {
            take(prefix, base, mcore::DeviceRegister{r.name, r.offset, 4});
        }
    }
}

inline constexpr size_t kNamedRegisters = [] {
    size_t n = 0;
    for_each_module_register([&n](std::string_view, uint32_t, const mcore::DeviceRegister& r) {
        n += r.count <= kLongestRow ? r.count : 0;
    });
    return n;
}();

}  // namespace detail

// "MIOS_D8_MDASM4_DATA"; of a short row "MIOS_D8_MIRSM_SR0" and so on.
inline constexpr auto kRegisterNames = [] {
    std::array<NamedRegister, detail::kNamedRegisters> out{};
    size_t at = 0;
    detail::for_each_module_register([&](std::string_view prefix, uint32_t base, const mcore::DeviceRegister& r) {
        for (uint32_t k = 0; r.count <= detail::kLongestRow && k < r.count; k++) {
            NamedRegister& named = out[at++];
            auto end = std::ranges::copy(prefix, named.text.begin()).out;
            end = std::ranges::copy(r.name, end).out;
            if (r.count > 1) {
                *end = char('0' + k);
            }
            named.address = base + r.offset + k * r.stride;
            named.bytes = r.width;
        }
    });
    return out;
}();
static_assert(
    [] {
        for (size_t a = 0; a < kRegisterNames.size(); a++) {
            for (size_t b = 0; b < a; b++) {
                if (kRegisterNames[a].name() == kRegisterNames[b].name()) {
                    return false;
                }
            }
        }
        return true;
    }(),
    "two registers of one name");

}  // namespace sim::sc560002
