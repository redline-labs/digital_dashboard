// The e200 and the PowerPC embedded ABI on it, for the decompiler (sims/decompile). The registers are where lift.h has
// them.
//
// The EABI: arguments in r3 to r10, a long long or a double in two of them (an odd one and the next, the high half
// first), the rest on the stack from 8(r1), which is above the caller's back chain and the place where the function
// saves LR; a result in r3 or r3:r4. r14 to r31, r1 and CR2 to CR4 are the caller's. r2 and r13 point into the small
// data areas, always. A float is in a general register, for the SPE has no others.
#pragma once

#include <array>
#include <string_view>

#include "decompile/language.h"
#include "e200/lift.h"

namespace sim::e200 {

namespace language {
using namespace std::string_view_literals;
namespace at = pcode_register;

inline constexpr std::array kGeneralNames{
    "r0"sv,  "r1"sv,  "r2"sv,  "r3"sv,  "r4"sv,  "r5"sv,  "r6"sv,  "r7"sv,  "r8"sv,  "r9"sv,  "r10"sv,
    "r11"sv, "r12"sv, "r13"sv, "r14"sv, "r15"sv, "r16"sv, "r17"sv, "r18"sv, "r19"sv, "r20"sv, "r21"sv,
    "r22"sv, "r23"sv, "r24"sv, "r25"sv, "r26"sv, "r27"sv, "r28"sv, "r29"sv, "r30"sv, "r31"sv};
inline constexpr std::array kConditionNames{
    "cr0_lt"sv, "cr0_gt"sv, "cr0_eq"sv, "cr0_so"sv, "cr1_lt"sv, "cr1_gt"sv, "cr1_eq"sv, "cr1_so"sv,
    "cr2_lt"sv, "cr2_gt"sv, "cr2_eq"sv, "cr2_so"sv, "cr3_lt"sv, "cr3_gt"sv, "cr3_eq"sv, "cr3_so"sv,
    "cr4_lt"sv, "cr4_gt"sv, "cr4_eq"sv, "cr4_so"sv, "cr5_lt"sv, "cr5_gt"sv, "cr5_eq"sv, "cr5_so"sv,
    "cr6_lt"sv, "cr6_gt"sv, "cr6_eq"sv, "cr6_so"sv, "cr7_lt"sv, "cr7_gt"sv, "cr7_eq"sv, "cr7_so"sv};
inline constexpr auto kOthers = std::to_array<decompile::Register>({
    {"lr", at::kLr, 4}, {"ctr", at::kCtr, 4}, {"pc", at::kPc, 4},
    {"so", at::kSo, 1}, {"ov", at::kOv, 1},   {"ca", at::kCa, 1},
});
inline constexpr auto kRegisters = [] {
    std::array<decompile::Register, kGeneralNames.size() + kConditionNames.size() + kOthers.size()> all{};
    size_t count = 0;
    for (uint16_t k = 0; k < kGeneralNames.size(); ++k) {
        all[count++] = {kGeneralNames[k], uint16_t(4 * k), 4};
    }
    for (uint16_t k = 0; k < kConditionNames.size(); ++k) {
        all[count++] = {kConditionNames[k], uint16_t(at::kCr + k), 1};
    }
    for (const decompile::Register& r : kOthers) {
        all[count++] = r;
    }
    return all;
}();
static_assert([] {
    for (const auto& a : kRegisters) {
        for (const auto& b : kRegisters) {
            if (&a != &b && a.offset < b.offset + b.size && b.offset < a.offset + a.size) {
                return false;
            }
        }
    }
    return true;
}(), "two registers are in one place");

inline constexpr std::array kUserOperations{
    "read_spr"sv, "write_spr"sv, "read_msr"sv, "write_msr"sv, "enable_interrupts"sv, "disable_interrupts"sv,
    "restore_interrupts"sv, "system_call"sv, "trap"sv, "wait_for_interrupt"sv, "reserve"sv, "store_conditional"sv,
    "clear_cache_line"sv, "swap_bytes_16"sv, "swap_bytes_32"sv, "write_tlb"sv, "read_tlb"sv, "search_tlb"sv,
    "invalidate_tlb"sv, "from_signed_fraction"sv, "from_unsigned_fraction"sv, "to_signed_fraction"sv,
    "to_unsigned_fraction"sv};
static_assert(kUserOperations.size() == size_t(UserOp::Count_) && kUserOperations[size_t(UserOp::Trap)] == "trap" &&
              kUserOperations[size_t(UserOp::SwapBytes4)] == "swap_bytes_32" &&
              kUserOperations[size_t(UserOp::InvalidateTlb)] == "invalidate_tlb");

inline constexpr std::array kArguments{"r3"sv, "r4"sv, "r5"sv, "r6"sv, "r7"sv, "r8"sv, "r9"sv, "r10"sv};
inline constexpr std::array<decompile::RegisterPair, 4> kLongArguments{
    {{"r3", "r4"}, {"r5", "r6"}, {"r7", "r8"}, {"r9", "r10"}}};

// The registers that a call leaves alone, or the others that are not arguments.
constexpr bool is_preserved(std::string_view name) {
    for (size_t k = 0; k < kGeneralNames.size(); ++k) {
        if (kGeneralNames[k] == name) {
            return k == 1 || k == 2 || k >= 13;
        }
    }
    return name.starts_with("cr2_") || name.starts_with("cr3_") || name.starts_with("cr4_");
}
template <bool kPreservedOnes>
inline constexpr auto kNames = [] {
    constexpr auto wanted = [](const decompile::Register& r) {
        for (const std::string_view argument : kArguments) {
            if (r.name == argument) {
                return false;
            }
        }
        return r.name != "pc" && is_preserved(r.name) == kPreservedOnes;
    };
    constexpr size_t kCount = [&] {
        size_t count = 0;
        for (const decompile::Register& r : kRegisters) {
            count += wanted(r) ? 1u : 0u;
        }
        return count;
    }();
    std::array<std::string_view, kCount> names{};
    size_t count = 0;
    for (const decompile::Register& r : kRegisters) {
        if (wanted(r)) {
            names[count++] = r.name;
        }
    }
    return names;
}();
static_assert(kNames<true>.size() == 3 + 18 + 12 && kNames<true>.front() == "r1");
static_assert(kNames<false>.size() == 3 + 20 + 5 && kNames<false>.front() == "r0");

inline constexpr std::array<decompile::Convention, 1> kConventions{{
    {.name = "eabi", .arguments = kArguments, .long_arguments = kLongArguments, .stack_arguments = 8, .result = "r3",
     .long_result = {"r3", "r4"}, .preserved = kNames<true>, .clobbered = kNames<false>},
}};
}  // namespace language

// What differs between chips and programs.
struct Surroundings {
    std::span<const decompile::Range> volatile_ranges;
    std::span<const decompile::ChipRegister> registers;
    decompile::Range tables{1, 0};  // where a constant that something is added to is a table's address
    std::span<const decompile::RegisterValue> at_entry;  // of the small data pointers
};
constexpr decompile::Language eabi_language(std::string_view name, const Surroundings& where) {
    return {.name = name,
            .order = std::endian::big,
            .alignment = 4,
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
            .at_entry = where.at_entry,
            .program_counter = "pc",
            .stack_pointer = "r1",
            .system_stack = {},
            .return_address = "lr",
            .conventions = language::kConventions};
}
static_assert(decompile::names_registers_only(eabi_language("", {})));

}  // namespace sim::e200
