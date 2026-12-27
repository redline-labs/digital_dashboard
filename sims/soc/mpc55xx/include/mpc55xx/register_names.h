// The MPC5554's registers by address, under the reference manual's names: those of the modules that are modelled, and a
// few that a start-up looks at. Those that come in rows (PSRn, message buffers) are left out.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

#include "flexcan/registers.h"
#include "mpc55xx/map.h"

namespace sim::mpc55xx {

struct NamedRegister {
    std::string_view name;
    uint32_t address;
    uint8_t bytes = 4;
};

namespace detail {
namespace can = peripherals::flexcan;
inline constexpr uint32_t kA = map::kFlexCanA, kB = map::kFlexCanB, kC = map::kFlexCanC;
}  // namespace detail

inline constexpr auto kRegisterNames = std::to_array<NamedRegister>({
    {"FMPLL_SYNCR", 0xC3F80000}, {"FMPLL_SYNSR", 0xC3F80004}, {"SIU_MIDR", 0xC3F90004}, {"SIU_RSR", 0xC3F9000C},
    {"SIU_SRCR", 0xC3F90010},
    {"INTC_MCR", map::kIntc}, {"INTC_CPR", map::kIntc + 0x08}, {"INTC_IACKR", map::kIntc + 0x10},
    {"INTC_EOIR", map::kIntc + 0x18},
    {"ESCIA_CR1", map::kEsciA}, {"ESCIA_CR2", map::kEsciA + 4, 2}, {"ESCIA_DR", map::kEsciA + 6, 2},
    {"ESCIA_SR", map::kEsciA + 8},
    {"CANA_MCR", detail::kA + detail::can::kMcr}, {"CANA_CR", detail::kA + detail::can::kCr},
    {"CANA_TIMER", detail::kA + detail::can::kTimer}, {"CANA_RXGMASK", detail::kA + detail::can::kRxGlobalMask},
    {"CANA_RX14MASK", detail::kA + detail::can::kRx14Mask}, {"CANA_RX15MASK", detail::kA + detail::can::kRx15Mask},
    {"CANA_ECR", detail::kA + detail::can::kEcr}, {"CANA_ESR", detail::kA + detail::can::kEsr},
    {"CANA_IMRH", detail::kA + detail::can::kImrh}, {"CANA_IMRL", detail::kA + detail::can::kImrl},
    {"CANA_IFRH", detail::kA + detail::can::kIfrh}, {"CANA_IFRL", detail::kA + detail::can::kIfrl},
    {"CANB_MCR", detail::kB + detail::can::kMcr}, {"CANB_CR", detail::kB + detail::can::kCr},
    {"CANB_TIMER", detail::kB + detail::can::kTimer}, {"CANB_RXGMASK", detail::kB + detail::can::kRxGlobalMask},
    {"CANB_RX14MASK", detail::kB + detail::can::kRx14Mask}, {"CANB_RX15MASK", detail::kB + detail::can::kRx15Mask},
    {"CANB_ECR", detail::kB + detail::can::kEcr}, {"CANB_ESR", detail::kB + detail::can::kEsr},
    {"CANB_IMRH", detail::kB + detail::can::kImrh}, {"CANB_IMRL", detail::kB + detail::can::kImrl},
    {"CANB_IFRH", detail::kB + detail::can::kIfrh}, {"CANB_IFRL", detail::kB + detail::can::kIfrl},
    {"CANC_MCR", detail::kC + detail::can::kMcr}, {"CANC_CR", detail::kC + detail::can::kCr},
    {"CANC_TIMER", detail::kC + detail::can::kTimer}, {"CANC_RXGMASK", detail::kC + detail::can::kRxGlobalMask},
    {"CANC_RX14MASK", detail::kC + detail::can::kRx14Mask}, {"CANC_RX15MASK", detail::kC + detail::can::kRx15Mask},
    {"CANC_ECR", detail::kC + detail::can::kEcr}, {"CANC_ESR", detail::kC + detail::can::kEsr},
    {"CANC_IMRH", detail::kC + detail::can::kImrh}, {"CANC_IMRL", detail::kC + detail::can::kImrl},
    {"CANC_IFRH", detail::kC + detail::can::kIfrh}, {"CANC_IFRL", detail::kC + detail::can::kIfrl},
});
static_assert(std::ranges::all_of(kRegisterNames, [](const NamedRegister& r) {
    const auto in = [&r](const auto& w) { return r.address >= w.base && r.address + r.bytes <= w.base + w.size; };
    return std::ranges::any_of(kWindows, in) || std::ranges::any_of(kStubs, in);
}), "a register where no module has any");
static_assert(std::ranges::adjacent_find(kRegisterNames, [](const NamedRegister& a, const NamedRegister& b) {
                  return b.address < a.address + a.bytes;
              }) == kRegisterNames.end(), "in order, and none lies in another");

}  // namespace sim::mpc55xx
