// The M·CORE and its ABI, for the decompiler (sims/decompile). The registers are where lift.h has them.
//
// Arguments are in r2 to r7, a long long or a double in two of them (an even one and the next, the high half first),
// the rest on the stack from 0(r0); a result in r2 or r2:r3. r8 to r14 and the stack pointer r0 are the caller's. (As
// GCC's code has it: what it makes of functions with such arguments is where this is from.)
#pragma once

#include <array>
#include <bit>
#include <string_view>

#include "decompile/language.h"
#include "mcore/lift.h"

namespace sim::mcore {

namespace language {
using namespace std::string_view_literals;

inline constexpr std::array kGeneralNames{"r0"sv, "r1"sv, "r2"sv,  "r3"sv,  "r4"sv,  "r5"sv,  "r6"sv,  "r7"sv,
                                          "r8"sv, "r9"sv, "r10"sv, "r11"sv, "r12"sv, "r13"sv, "r14"sv, "r15"sv};
inline constexpr auto kRegisters = [] {
    std::array<decompile::Register, kGeneralNames.size() + 2> all{};
    for (uint16_t k = 0; k < kGeneralNames.size(); ++k) {
        all[k] = {kGeneralNames[k], uint16_t(4 * k), 4};
    }
    all[kGeneralNames.size()] = {"pc", pcode_register::kPc, 4};
    all[kGeneralNames.size() + 1] = {"c", pcode_register::kC, 1};
    return all;
}();

inline constexpr std::array kUserOperations{
    "read_psr"sv, "write_psr"sv, "read_control"sv, "write_control"sv, "enable"sv, "disable"sv, "select_registers"sv,
    "hold_interrupts"sv, "reverse_bits"sv, "trap"sv, "breakpoint"sv, "stop"sv, "wait"sv, "doze"sv};
static_assert(kUserOperations.size() == size_t(UserOp::Count_) && kUserOperations[size_t(UserOp::Trap)] == "trap" &&
              kUserOperations[size_t(UserOp::Doze)] == "doze");

inline constexpr std::array kArguments{"r2"sv, "r3"sv, "r4"sv, "r5"sv, "r6"sv, "r7"sv};
inline constexpr std::array<decompile::RegisterPair, 3> kLongArguments{{{"r2", "r3"}, {"r4", "r5"}, {"r6", "r7"}}};
inline constexpr std::array kPreserved{"r0"sv,  "r8"sv,  "r9"sv,  "r10"sv,
                                       "r11"sv, "r12"sv, "r13"sv, "r14"sv};
inline constexpr std::array kClobbered{"r1"sv, "r15"sv, "c"sv};

inline constexpr std::array<decompile::Convention, 1> kConventions{{
    {.name = "abi", .arguments = kArguments, .long_arguments = kLongArguments, .stack_arguments = 0, .result = "r2",
     .long_result = {"r2", "r3"}, .preserved = kPreserved, .clobbered = kClobbered},
}};
}  // namespace language

// What differs between chips and programs.
struct Surroundings {
    std::span<const decompile::Range> volatile_ranges;
    std::span<const decompile::ChipRegister> registers;
    decompile::Range tables{1, 0};  // where a constant that something is added to is a table's address
};
constexpr decompile::Language abi_language(std::string_view name, const Surroundings& where) {
    return {.name = name,
            .order = std::endian::big,
            .alignment = 2,
            .pointer_size = 4,
            .int_size = 4,
            .double_size = 8,
            .data_alignment = 8,
            .register_size = 4,
            .registers = language::kRegisters,
            .user_operations = language::kUserOperations,
            .volatile_ranges = where.volatile_ranges,
            .chip_registers = where.registers,
            .tables = where.tables,
            .at_entry = {},
            .program_counter = "pc",
            .stack_pointer = "r0",
            .system_stack = {},
            .return_address = "r15",
            .conventions = language::kConventions};
}
static_assert(decompile::names_registers_only(abi_language("", {})));

}  // namespace sim::mcore
