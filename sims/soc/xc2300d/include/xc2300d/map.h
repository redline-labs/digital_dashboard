// Where the XC2300D's peripherals are and which interrupt nodes they raise, checked at compile time. The SoC
// (xc2300d/soc.h) maps its devices from these tables.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "c166/core.h"
#include "common/soc_map.h"
#include "xc2300d/layout.h"
#include "xc2300d/registers.h"

namespace sim::xc2300d {

enum class Module : uint8_t { Scu, Ports, Gpt, Capcom2, Ccu60, Ccu63, Adc, Usic0Ch0, Usic0Ch1, Usic1Ch0, Usic1Ch1, Can };

inline constexpr auto kPlacements = std::to_array<common::Placement<Module, c166::Access>>({
    {Module::Scu, 0, layout::scu::kRegisters},
    {Module::Ports, 0, layout::ports::kRegisters},
    {Module::Gpt, 0, layout::gpt::kRegisters},
    {Module::Capcom2, 0, layout::capcom2::kRegisters},
    {Module::Ccu60, kCcu60Base, layout::ccu6::kRegisters},
    {Module::Ccu63, kCcu63Base, layout::ccu6::kRegisters},
    {Module::Adc, 0, layout::adc::kRegisters},
    {Module::Usic0Ch0, kUsic0Base, layout::usic::kRegisters},
    {Module::Usic0Ch1, kUsic0Base + 0x200, layout::usic::kRegisters},
    {Module::Usic1Ch0, kUsic1Base, layout::usic::kRegisters},
    {Module::Usic1Ch1, kUsic1Base + 0x200, layout::usic::kRegisters},
    {Module::Can, 0, layout::multican::kRegisters},
});

// The nodes each peripheral requests.
struct NodeUse {
    Module module;
    unsigned first;
    unsigned count;
    constexpr common::AddressRange range() const {
        return {first, count};
    }
};
inline constexpr auto kNodeUses = std::to_array<NodeUse>({
    {Module::Capcom2, kNodeCc16, 16},
    {Module::Capcom2, kNodeT7, 2},
    {Module::Gpt, kNodeT2, 3},
    {Module::Adc, kNodeAdc, 4},
    {Module::Ccu60, kNodeCcu60, 4},
    {Module::Ccu63, kNodeCcu63, 4},
    {Module::Can, kNodeCan, 8},
    {Module::Usic0Ch0, kNodeUsic, 3},
    {Module::Usic0Ch1, kNodeUsic + 3, 3},
    {Module::Usic1Ch0, kNodeUsic + 6, 3},
    {Module::Usic1Ch1, kNodeUsic + 9, 3},
});

// Of a module there are several of: what its device is built with.
consteval uint32_t base_of(Module module) {
    return std::ranges::find(kPlacements, module, &common::Placement<Module, c166::Access>::module)->base;
}
consteval unsigned first_node_of(Module module) {
    return std::ranges::find(kNodeUses, module, &NodeUse::module)->first;
}

namespace detail {
inline constexpr auto kPlaced = common::placed_ranges<kPlacements, 2>();
inline constexpr auto kMachine = std::to_array<common::Placement<Module, c166::Access>>({{Module::Scu, 0, c166::kMachineRegisters}});
inline constexpr auto kAll = [] {
    std::array<common::AddressRange, kNodes.size()> ic{};  // the nodes' xxIC registers
    std::ranges::transform(kNodes, ic.begin(), [](const Node& n) { return common::AddressRange{n.ic, 2}; });
    return common::ranges_of(kPlaced, common::placed_ranges<kMachine, 2>(), ic);
}();
}  // namespace detail
static_assert(common::are_disjoint(detail::kAll), "two of the XC2300D's peripherals have the same register");
static_assert(common::are_aligned(detail::kAll, 2), "a register is a word");
static_assert(std::ranges::all_of(detail::kAll, [](const common::AddressRange& r) {
                  const auto first = uint32_t(r.base);
                  const auto last = uint32_t(r.end() - 2);
                  return c166::in_io(first) && c166::in_io(last) && first >> 16 == last >> 16;
              }), "a register is outside segments 0 and 20h");
static_assert(common::has_every_module(kPlacements, Module::Can), "a peripheral has no registers");

static_assert(common::are_disjoint(common::ranges_of(kNodeUses), 0x80), "an interrupt node has two peripherals");
static_assert(std::ranges::all_of(kNodeUses, [](const NodeUse& use) {
                  for (unsigned n = use.first; n < use.first + use.count; n++) {
                      if (std::ranges::find(kNodes, n, [](const Node& node) { return unsigned{node.number}; }) == kNodes.end()) {
                          return false;
                      }
                  }
                  return true;
              }), "a peripheral requests a node the part does not have");
static_assert([] {
    std::array<common::AddressRange, kNodes.size()> numbers{};
    std::ranges::transform(kNodes, numbers.begin(), [](const Node& n) { return common::AddressRange{n.number, 1}; });
    return common::are_disjoint(numbers, 0x80);
}(), "two nodes have one number");

}  // namespace sim::xc2300d
