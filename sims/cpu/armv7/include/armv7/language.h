// The ARMv7 and its procedure call standard (AAPCS), for the decompiler (sims/decompile). The registers are where
// lift.h has them.
//
// Arguments are in r0 to r3, a long long in r0:r1 or r2:r3 (the low half first), the rest on the stack from where the
// stack pointer is; a result in r0 or r0:r1. r4 to r11 and the stack pointer are the caller's. r9 may be the
// platform's, and is then not anybody's: it is among the caller's here.
//
// It is the variant for a VFP, in which a float is in s0 to s15, a double in d0 to d7, and a result in s0 or d0; d8 to
// d15 are the caller's. (A float behind a double goes into what an earlier one left free, which nobody is told here.)
#pragma once

#include <algorithm>
#include <array>
#include <span>
#include <string_view>

#include "armv7/lift.h"
#include "armv7/neon.h"
#include "decompile/language.h"

namespace sim::armv7 {

namespace language {
using namespace std::string_view_literals;
namespace at = pcode_register;

inline constexpr auto kCoreRegisters = std::to_array<decompile::Register>({
    {"r0", 0x00, 4},         {"r1", 0x04, 4},         {"r2", 0x08, 4},         {"r3", 0x0C, 4},
    {"r4", 0x10, 4},         {"r5", 0x14, 4},         {"r6", 0x18, 4},         {"r7", 0x1C, 4},
    {"r8", 0x20, 4},         {"r9", 0x24, 4},         {"r10", 0x28, 4},        {"r11", 0x2C, 4},
    {"r12", 0x30, 4},        {"sp", 0x34, 4},         {"lr", 0x38, 4},         {"pc", at::kPc, 4},
    {"flag_n", at::kN, 1},   {"flag_z", at::kZ, 1},   {"flag_c", at::kC, 1},   {"flag_v", at::kV, 1},
    {"flag_q", at::kQ, 1},   {"ge0", at::kGe, 1},     {"ge1", at::kGe + 1, 1}, {"ge2", at::kGe + 2, 1},
    {"ge3", at::kGe + 3, 1}, {"fp_n", at::kFloatN, 1}, {"fp_z", at::kFloatZ, 1}, {"fp_c", at::kFloatC, 1},
    {"fp_v", at::kFloatV, 1},
});
inline constexpr std::array kSingles{
    "s0"sv,  "s1"sv,  "s2"sv,  "s3"sv,  "s4"sv,  "s5"sv,  "s6"sv,  "s7"sv,  "s8"sv,  "s9"sv,  "s10"sv,
    "s11"sv, "s12"sv, "s13"sv, "s14"sv, "s15"sv, "s16"sv, "s17"sv, "s18"sv, "s19"sv, "s20"sv, "s21"sv,
    "s22"sv, "s23"sv, "s24"sv, "s25"sv, "s26"sv, "s27"sv, "s28"sv, "s29"sv, "s30"sv, "s31"sv};
inline constexpr std::array kDoubles{
    "d0"sv,  "d1"sv,  "d2"sv,  "d3"sv,  "d4"sv,  "d5"sv,  "d6"sv,  "d7"sv,  "d8"sv,  "d9"sv,  "d10"sv,
    "d11"sv, "d12"sv, "d13"sv, "d14"sv, "d15"sv, "d16"sv, "d17"sv, "d18"sv, "d19"sv, "d20"sv, "d21"sv,
    "d22"sv, "d23"sv, "d24"sv, "d25"sv, "d26"sv, "d27"sv, "d28"sv, "d29"sv, "d30"sv, "d31"sv};
inline constexpr std::array kQuads{"q0"sv, "q1"sv, "q2"sv,  "q3"sv,  "q4"sv,  "q5"sv,  "q6"sv,  "q7"sv,
                                   "q8"sv, "q9"sv, "q10"sv, "q11"sv, "q12"sv, "q13"sv, "q14"sv, "q15"sv};
inline constexpr auto kRegisters = [] {
    std::array<decompile::Register, kCoreRegisters.size() + kSingles.size() + kDoubles.size() + kQuads.size()> all{};
    auto to = std::ranges::copy(kCoreRegisters, all.begin()).out;
    const auto add = [&to](std::span<const std::string_view> names, uint8_t size) {
        for (size_t n = 0; n < names.size(); ++n) {
            *to++ = {names[n], uint16_t(at::kExtension + size * n), size};
        }
    };
    add(kSingles, 4);
    add(kDoubles, 8);
    add(kQuads, 16);
    return all;
}();

inline constexpr std::array kPlainOperations{
    "saturate_signed"sv, "saturate_unsigned"sv, "saturated_sum"sv, "saturated_difference"sv, "reverse_bytes"sv,
    "reverse_bits"sv, "mark_exclusive"sv, "claim_exclusive"sv, "clear_exclusive"sv, "read_cp15"sv, "write_cp15"sv,
    "read_cpsr"sv, "read_spsr"sv, "write_cpsr"sv, "write_spsr"sv, "enable_interrupts"sv, "disable_interrupts"sv,
    "change_mode"sv, "set_big_endian"sv, "system_call"sv, "secure_monitor_call"sv, "breakpoint"sv, "trap"sv,
    "wait_for_interrupt"sv, "wait_for_event"sv, "send_event"sv, "restore_status"sv, "save_return_state"sv,
    "load_user_registers"sv, "store_user_registers"sv, "read_fpscr"sv, "write_fpscr"sv, "read_extension_register"sv,
    "write_extension_register"sv, "to_half"sv, "from_half"sv, "deinterleave2"sv, "deinterleave3"sv, "deinterleave4"sv,
    "interleave2"sv, "interleave3"sv, "interleave4"sv};
static_assert(kPlainOperations.size() == size_t(UserOp::Count_) &&
              kPlainOperations[size_t(UserOp::ClearExclusive)] == "clear_exclusive" &&
              kPlainOperations[size_t(UserOp::DisableInterrupts)] == "disable_interrupts" &&
              kPlainOperations[size_t(UserOp::Breakpoint)] == "breakpoint" &&
              kPlainOperations[size_t(UserOp::StoreUserRegisters)] == "store_user_registers" &&
              kPlainOperations[size_t(UserOp::ToHalf)] == "to_half" &&
              kPlainOperations[size_t(UserOp::Interleave2)] == "interleave2");
inline constexpr auto kUserOperations = [] {
    std::array<std::string_view, kPlainOperations.size() + neon::kNames.count> names{};
    std::ranges::copy(kPlainOperations, names.begin());
    for (size_t k = 0; k < neon::kNames.count; ++k) {
        names.at(kPlainOperations.size() + k) = neon::kNames.name.at(k).view();
    }
    return names;
}();
static_assert(kUserOperations[user_operation(NeonOp::Vcge, true)] == "vcge_u" &&
              kUserOperations[user_operation(NeonOp::Vtbl, false)] == "vtbl");

inline constexpr std::array kArguments{"r0"sv, "r1"sv, "r2"sv, "r3"sv};
inline constexpr std::array<decompile::RegisterPair, 2> kLongArguments{{{"r1", "r0"}, {"r3", "r2"}}};
inline constexpr auto kFloatArguments = std::span(kSingles).first<16>();
inline constexpr auto kDoubleArguments = std::span(kDoubles).first<8>();
// (of the extension's the longest, which are the others too)
inline constexpr std::array kPreserved{"r4"sv,  "r5"sv, "r6"sv, "r7"sv, "r8"sv, "r9"sv, "r10"sv,
                                       "r11"sv, "sp"sv, "q4"sv, "q5"sv, "q6"sv, "q7"sv};
// (which leaves the PC, that is of no convention)
inline constexpr auto kClobbered = [] {
    std::array<std::string_view, kCoreRegisters.size() + kQuads.size() - kArguments.size() - kPreserved.size() - 1>
        names{};
    size_t count = 0;
    const auto add = [&](std::string_view name) {
        if (name != "pc" && !std::ranges::contains(kArguments, name) && !std::ranges::contains(kPreserved, name)) {
            names.at(count++) = name;
        }
    };
    for (const decompile::Register& r : kCoreRegisters) {
        add(r.name);
    }
    for (const std::string_view name : kQuads) {
        add(name);
    }
    return names;
}();
static_assert(kClobbered.front() == "r12" && kClobbered[1] == "lr" && kClobbered.back() == "q15");

inline constexpr std::array<decompile::Convention, 1> kConventions{{
    {.name = "aapcs", .arguments = kArguments, .long_arguments = kLongArguments, .float_arguments = kFloatArguments,
     .double_arguments = kDoubleArguments, .result = "r0", .long_result = {"r1", "r0"}, .float_result = "s0",
     .double_result = "d0", .preserved = kPreserved, .clobbered = kClobbered},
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
            .register_size = 8,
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
