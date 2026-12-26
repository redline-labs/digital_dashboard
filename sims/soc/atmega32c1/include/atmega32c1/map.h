// Which of the ATmega32C1's peripherals has which registers and vectors, checked at compile time. The SoC
// (atmega32c1/soc.h) maps its devices from these tables.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "atmega32c1/registers.h"
#include "atmega32c1/timer.h"
#include "avr/core.h"
#include "common/soc_map.h"

namespace sim::atmega32c1 {

enum class Module : uint8_t { System, Ports, Timer0, Timer1, Can, Eeprom };

namespace layout {
using avr::Access;
using avr::RegisterRange;

inline constexpr auto kSystem = std::to_array<RegisterRange>({
    {reg::MCUSR, reg::MCUCR, Access::Plain, Access::Device},
    {reg::SMCR, reg::SMCR, Access::Plain, Access::Device},
    {reg::WDTCSR, reg::WDTCSR, Access::Plain, Access::Device},
    {reg::GPIOR0, reg::GPIOR0},
    {reg::GPIOR1, reg::GPIOR2},
});

// PIN, DDR and PORT of B to E; the device keeps PIN current
inline constexpr auto kPorts = std::to_array<RegisterRange>({{reg::PINB, reg::PORTE, Access::Plain, Access::Device}});

inline constexpr auto kCan = std::to_array<RegisterRange>({
    {reg::CANGCON, reg::CANTCON, Access::Plain, Access::Device},
    {reg::CANTIML, reg::CANTIMH, Access::Device, Access::Device},
    {reg::CANTTCL, reg::CANSTMH, Access::Plain, Access::Device},
    {reg::CANMSG, reg::CANMSG, Access::Device, Access::Device},
});

inline constexpr auto kEeprom = std::to_array<RegisterRange>({
    {reg::EECR, reg::EECR, Access::Plain, Access::Device},
    {reg::EEDR, reg::EEARH},
});

// A 16-bit register is two addresses.
template <const TimerLayout& T>
constexpr auto timer() {
    constexpr uint16_t kHigh = T.wide ? 1 : 0;
    std::array<RegisterRange, T.icr != 0 ? 8 : 7> out{{
        {T.tccra, T.tccra, Access::Plain, Access::Device},
        {T.tccrb, T.tccrb, Access::Plain, Access::Device},
        {T.tcnt, uint32_t{T.tcnt} + kHigh, Access::Device, Access::Device},
        {T.ocra, uint32_t{T.ocra} + kHigh, Access::Plain, Access::Device},
        {T.ocrb, uint32_t{T.ocrb} + kHigh, Access::Plain, Access::Device},
        // an interrupt's mask is often written to what it was, or while its flag is down: the device keeps the gate
        {T.timsk, T.timsk, Access::Plain, Access::Gated},
        {T.tifr, T.tifr, Access::Device, Access::Device},
    }};
    if constexpr (T.icr != 0) {
        out.back() = {T.icr, uint32_t{T.icr} + kHigh, Access::Plain, Access::Device};
    }
    return out;
}
inline constexpr auto kTimer0Registers = timer<kTimer0>();
inline constexpr auto kTimer1Registers = timer<kTimer1>();
}  // namespace layout

// Every address on this part is the data space's own, so the bases are 0.
inline constexpr auto kPlacements = std::to_array<common::Placement<Module, avr::Access>>({
    {Module::System, 0, layout::kSystem},
    {Module::Ports, 0, layout::kPorts},
    {Module::Timer0, 0, layout::kTimer0Registers},
    {Module::Timer1, 0, layout::kTimer1Registers},
    {Module::Can, 0, layout::kCan},
    {Module::Eeprom, 0, layout::kEeprom},
});

struct VectorOwner {
    unsigned vector;
    Module module;
    constexpr common::AddressRange range() const {
        return {vector, 1};
    }
};
inline constexpr auto kVectors = std::to_array<VectorOwner>({
    {vector::kWatchdog, Module::System},
    {kTimer0.overflow, Module::Timer0},
    {kTimer0.compare_a, Module::Timer0},
    {kTimer0.compare_b, Module::Timer0},
    {kTimer1.overflow, Module::Timer1},
    {kTimer1.compare_a, Module::Timer1},
    {kTimer1.compare_b, Module::Timer1},
    {vector::kCan, Module::Can},
    {vector::kCanTimerOverrun, Module::Can},
    {vector::kEepromReady, Module::Eeprom},
});

namespace detail {
inline constexpr auto kPlaced = common::placed_ranges<kPlacements, 1>();
inline constexpr auto kMachine = std::to_array<common::Placement<Module, avr::Access>>({{Module::System, 0, avr::kMachineRegisters}});
}  // namespace detail
static_assert(common::are_disjoint(common::ranges_of(detail::kPlaced, common::placed_ranges<detail::kMachine, 1>()), 0x100),
              "two of the ATmega32C1's peripherals have the same register, or one is outside the I/O space");
static_assert(common::has_every_module(kPlacements, Module::Eeprom), "a peripheral has no registers");
static_assert(common::are_disjoint(common::ranges_of(kVectors), vector::kCount), "a vector has two owners");

// What a debugger lists by name: each register once, in the I/O space.
static_assert([] {
    std::array<common::AddressRange, std::size(kRegisterNames)> named{};
    std::ranges::transform(kRegisterNames, named.begin(),
                           [](const NamedRegister& r) { return common::AddressRange{r.address, r.bytes}; });
    return common::are_disjoint(named, 0x100);
}(), "two names for one register");

}  // namespace sim::atmega32c1
