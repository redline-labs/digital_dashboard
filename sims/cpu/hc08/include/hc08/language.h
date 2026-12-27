// The CPU08 and Cosmic's conventions on it, for the decompiler (sims/decompile). The registers are where lift.h has them.
//
// Cosmic: the first argument is in X:A if it is an int or a pointer, in A if it is a char; the others are on the stack,
// a char as an int, for the caller to take off again. A result is in X:A or A. A long is neither passed nor returned in
// registers: the compiler has a place in page zero for one. No register is kept over a call.
//
// The library that does arithmetic for the compiler takes a pointer in H:X and a byte in A: a convention of its own.
#pragma once

#include <array>
#include <string_view>

#include "decompile/language.h"
#include "hc08/lift.h"

namespace sim::hc08 {

namespace language {
using namespace std::string_view_literals;
namespace at = pcode_register;

inline constexpr auto kRegisters = std::to_array<decompile::Register>({
    {"HX", at::kH, 2}, {"XA", at::kX, 2}, {"H", at::kH, 1}, {"X", at::kX, 1}, {"A", at::kA, 1},
    {"SP", at::kSp, 2}, {"PC", at::kPc, 2}, {"retaddr", at::kReturn, 2},
    {"CF", at::kFlags, 1}, {"ZF", at::kFlags + 1, 1}, {"NF", at::kFlags + 2, 1}, {"HF", at::kFlags + 4, 1},
    {"VF", at::kFlags + 7, 1},
});
static_assert(at::kX == at::kH + 1 && at::kA == at::kX + 1, "H:X and X:A are words");

inline constexpr std::array kUserOperations{"enable_interrupts"sv, "disable_interrupts"sv, "interrupts_masked"sv,
                                            "irq_pin"sv, "read_status"sv, "write_status"sv, "software_interrupt"sv,
                                            "stop"sv, "wait"sv};
static_assert(kUserOperations.size() == size_t(UserOp::Wait) + 1 &&
              kUserOperations[size_t(UserOp::ReadStatus)] == "read_status");

inline constexpr std::array kArguments{"XA"sv};
inline constexpr std::array kLibraryArguments{"A"sv, "HX"sv};
inline constexpr std::array kPreserved{"SP"sv};
inline constexpr std::array kClobbered{"HX"sv, "A"sv, "CF"sv, "ZF"sv, "NF"sv, "HF"sv, "VF"sv};

inline constexpr std::array<decompile::Convention, 2> kConventions{{
    {.name = "cosmic", .arguments = kArguments, .long_arguments = {}, .stack_arguments = 2, .pushed_by_call = 2, .result = "XA",
     .preserved = kPreserved, .clobbered = kClobbered},
    {.name = "library", .arguments = kLibraryArguments, .long_arguments = {}, .stack_arguments = 2, .pushed_by_call = 2,
     .result = "XA", .preserved = kPreserved, .clobbered = kClobbered},
}};
}  // namespace language

// What differs between chips.
struct Chip {
    std::span<const decompile::Range> volatile_ranges;
    std::span<const decompile::ChipRegister> registers;
    decompile::Range tables;  // where a constant that something is added to is a table's address: the RAM and the flash
};
constexpr decompile::Language cosmic_language(std::string_view name, const Chip& chip) {
    return {.name = name,
            .order = std::endian::big,
            .alignment = 1,
            .pointer_size = 2,
            .data_alignment = 1,
            .register_size = 1,
            .registers = language::kRegisters,
            .user_operations = language::kUserOperations,
            .volatile_ranges = chip.volatile_ranges,
            .chip_registers = chip.registers,
            .tables = chip.tables,
            .at_entry = {},
            .program_counter = "PC",
            .stack_pointer = "SP",
            .stack_pointer_above = 1,
            .system_stack = {},
            .return_address = "retaddr",
            .conventions = language::kConventions};
}
static_assert(decompile::names_registers_only(cosmic_language("", {{}, {}, {1, 0}})));

}  // namespace sim::hc08
