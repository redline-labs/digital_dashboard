// The ARMv7 and its procedure call standard (AAPCS), for the decompiler (sims/decompile). The registers are where
// lift.h has them.
//
// Arguments are in r0 to r3, a long long or a double in r0:r1 or r2:r3 (the low half first), the rest on the stack from
// where the stack pointer is; a result in r0 or r0:r1. r4 to r11 and the stack pointer are the caller's. r9 may be the
// platform's, and is then not anybody's: it is among the caller's here.
#pragma once

#include <algorithm>
#include <array>
#include <span>
#include <string_view>

#include "armv7/lift.h"
#include "decompile/language.h"

namespace sim::armv7 {

namespace language {
using namespace std::string_view_literals;
namespace at = pcode_register;

inline constexpr auto kRegisters = std::to_array<decompile::Register>({
    {"r0", 0x00, 4},         {"r1", 0x04, 4},         {"r2", 0x08, 4},         {"r3", 0x0C, 4},
    {"r4", 0x10, 4},         {"r5", 0x14, 4},         {"r6", 0x18, 4},         {"r7", 0x1C, 4},
    {"r8", 0x20, 4},         {"r9", 0x24, 4},         {"r10", 0x28, 4},        {"r11", 0x2C, 4},
    {"r12", 0x30, 4},        {"sp", 0x34, 4},         {"lr", 0x38, 4},         {"pc", at::kPc, 4},
    {"flag_n", at::kN, 1},   {"flag_z", at::kZ, 1},   {"flag_c", at::kC, 1},   {"flag_v", at::kV, 1},
    {"flag_q", at::kQ, 1},   {"ge0", at::kGe, 1},     {"ge1", at::kGe + 1, 1}, {"ge2", at::kGe + 2, 1},
    {"ge3", at::kGe + 3, 1},
});

inline constexpr std::array kUserOperations{
    "saturate_signed"sv, "saturate_unsigned"sv, "saturated_sum"sv, "saturated_difference"sv, "reverse_bytes"sv,
    "reverse_bits"sv, "mark_exclusive"sv, "claim_exclusive"sv, "clear_exclusive"sv, "read_cp15"sv, "write_cp15"sv,
    "read_cpsr"sv, "read_spsr"sv, "write_cpsr"sv, "write_spsr"sv, "enable_interrupts"sv, "disable_interrupts"sv,
    "change_mode"sv, "set_big_endian"sv, "system_call"sv, "secure_monitor_call"sv, "breakpoint"sv,
    "wait_for_interrupt"sv, "wait_for_event"sv, "send_event"sv, "restore_status"sv, "save_return_state"sv,
    "load_user_registers"sv, "store_user_registers"sv};
static_assert(kUserOperations.size() == size_t(UserOp::Count_) &&
              kUserOperations[size_t(UserOp::ClearExclusive)] == "clear_exclusive" &&
              kUserOperations[size_t(UserOp::DisableInterrupts)] == "disable_interrupts" &&
              kUserOperations[size_t(UserOp::Breakpoint)] == "breakpoint" &&
              kUserOperations[size_t(UserOp::StoreUserRegisters)] == "store_user_registers");

inline constexpr std::array kArguments{"r0"sv, "r1"sv, "r2"sv, "r3"sv};
inline constexpr std::array<decompile::RegisterPair, 2> kLongArguments{{{"r1", "r0"}, {"r3", "r2"}}};
inline constexpr std::array kPreserved{"r4"sv, "r5"sv, "r6"sv, "r7"sv, "r8"sv, "r9"sv, "r10"sv, "r11"sv, "sp"sv};
// (which leaves the PC, that is of no convention)
inline constexpr auto kClobbered = [] {
    std::array<std::string_view, kRegisters.size() - kArguments.size() - kPreserved.size() - 1> names{};
    size_t count = 0;
    for (const decompile::Register& r : kRegisters) {
        if (r.name != "pc" && !std::ranges::contains(kArguments, r.name) &&
            !std::ranges::contains(kPreserved, r.name)) {
            names.at(count++) = r.name;
        }
    }
    return names;
}();
static_assert(kClobbered.front() == "r12" && kClobbered[1] == "lr" && kClobbered.back() == "ge3");

inline constexpr std::array<decompile::Convention, 1> kConventions{{
    {.name = "aapcs", .arguments = kArguments, .long_arguments = kLongArguments, .result = "r0",
     .long_result = {"r1", "r0"}, .preserved = kPreserved, .clobbered = kClobbered},
}};
}  // namespace language

// What differs between chips and programs.
struct Surroundings {
    std::span<const decompile::Range> volatile_ranges;
    std::span<const decompile::ChipRegister> registers;
    decompile::Range tables{1, 0};  // where a constant that something is added to is a table's address
};
constexpr decompile::Language aapcs_language(std::string_view name, const Surroundings& where) {
    return {.name = name,
            .order = std::endian::little,
            .alignment = 2,
            .pointer_size = 4,
            .code_pointer_tag = 1,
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
            .stack_pointer = "sp",
            .system_stack = {},
            .return_address = "lr",
            .conventions = language::kConventions};
}
static_assert(decompile::names_registers_only(aapcs_language("", {})));

}  // namespace sim::armv7
