// The CPU12 and CodeWarrior's convention on it, for the decompiler (sims/decompile). The registers are where lift.h has
// them.
//
// CodeWarrior pushes the arguments as they come and keeps the last in registers: a char in B, an int or a pointer in D, a
// long in X:D. On the stack each is as long as its type, and the caller takes them off again. A result is in B, D or X:D.
// No register is kept over a call. A far function, which is called with CALL and ends in RTC, has its caller's page on the
// stack too, so its arguments there are one byte further up.
//
// The routines of its library that take or leave anything elsewhere are known by themselves (routines.h).
#pragma once

#include <array>
#include <string_view>

#include "decompile/language.h"
#include "hcs12/lift.h"

namespace sim::hcs12 {

namespace language {
using namespace std::string_view_literals;
namespace at = pcode_register;

inline constexpr auto kRegisters = std::to_array<decompile::Register>({
    {"X", at::kX, 2}, {"D", at::kD, 2}, {"A", at::kA, 1}, {"B", at::kB, 1}, {"Y", at::kY, 2},
    {"SP", at::kSp, 2}, {"PC", at::kPc, 2}, {"retaddr", at::kReturn, 2},
    {"CF", at::kFlags, 1}, {"VF", at::kFlags + 1, 1}, {"ZF", at::kFlags + 2, 1}, {"NF", at::kFlags + 3, 1},
    {"HF", at::kFlags + 5, 1},
});
static_assert(at::kD == at::kX + 2 && at::kA == at::kD && at::kB == at::kA + 1, "A:B and X:D are words");

inline constexpr std::array kUserOperations{"enable_interrupts"sv, "disable_interrupts"sv, "read_status"sv, "write_status"sv,
                                            "software_interrupt"sv, "trap"sv, "stop"sv, "wait"sv, "background"sv};
static_assert(kUserOperations.size() == size_t(UserOp::Background) + 1 &&
              kUserOperations[size_t(UserOp::ReadStatus)] == "read_status");

inline constexpr std::array kArguments{"D"sv};
inline constexpr std::array<decompile::RegisterPair, 1> kLongArguments{{{"X", "D"}}};
inline constexpr std::array kPreserved{"SP"sv};
inline constexpr std::array kClobbered{"X"sv, "D"sv, "Y"sv, "CF"sv, "VF"sv, "ZF"sv, "NF"sv, "HF"sv};

constexpr decompile::Convention convention(std::string_view name, uint8_t frame) {
    return {.name = name, .from_the_last = true, .arguments = kArguments, .long_arguments = kLongArguments,
            .stack_arguments = frame, .pushed_by_call = frame, .result = "D", .long_result = {"X", "D"},
            .preserved = kPreserved, .clobbered = kClobbered};
}
inline constexpr size_t kNear = 0, kFar = 1;
inline constexpr std::array kConventions{convention("codewarrior", kNearFrame), convention("__far", kFarFrame)};
}  // namespace language

// What differs between chips.
struct Chip {
    std::span<const decompile::Range> volatile_ranges;
    std::span<const decompile::ChipRegister> registers;
    decompile::Range tables;  // where a constant that something is added to is a table's address: the RAM and the flash
};
constexpr decompile::Language codewarrior_language(std::string_view name, const Chip& chip) {
    return {.name = name,
            .order = std::endian::big,
            .alignment = 1,
            .pointer_size = 2,
            .data_alignment = 1,
            .register_size = 2,
            .registers = language::kRegisters,
            .user_operations = language::kUserOperations,
            .volatile_ranges = chip.volatile_ranges,
            .chip_registers = chip.registers,
            .tables = chip.tables,
            .at_entry = {},
            .program_counter = "PC",
            .stack_pointer = "SP",
            .system_stack = {},
            .return_address = "retaddr",
            .conventions = language::kConventions};
}
static_assert(decompile::names_registers_only(codewarrior_language("", {{}, {}, {1, 0}})));

}  // namespace sim::hcs12
