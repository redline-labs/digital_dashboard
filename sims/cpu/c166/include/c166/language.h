// The C166 and Keil's conventions on it, for the decompiler (sims/decompile). The registers are where lift.h has them.
//
// Keil C166: words in R8 to R12, a long or a far pointer in two that follow each other (low half first), the rest on the
// user stack, which is R0 (a long can have its low half in R12 and the high one there); results in RL4, R4 or R5:R4. R13 to R15 are the caller's. PUSH, POP and calls use the system
// stack, SP. The library that does arithmetic for the compiler takes its operands elsewhere: a convention of its own.
#pragma once

#include <array>
#include <string_view>

#include "c166/lift.h"
#include "decompile/language.h"

namespace sim::c166 {

namespace language {
using namespace std::string_view_literals;
namespace at = pcode_register;

inline constexpr std::array<std::string_view, 16> kWordNames{"r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7",
                                                             "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
inline constexpr std::array<std::string_view, 16> kByteNames{"RL0", "RH0", "RL1", "RH1", "RL2", "RH2", "RL3", "RH3",
                                                             "RL4", "RH4", "RL5", "RH5", "RL6", "RH6", "RL7", "RH7"};
inline constexpr auto kOthers = std::to_array<decompile::Register>({
    {"IP", at::kIp, 2}, {"MDL", at::kMdl, 2}, {"MDH", at::kMdh, 2}, {"SP", at::kSp, 2}, {"CP", at::kCp, 2},
    {"MDC", at::kMdc, 2}, {"DPP0", at::kDpp0, 2}, {"DPP1", at::kDpp0 + 2, 2}, {"DPP2", at::kDpp0 + 4, 2},
    {"DPP3", at::kDpp0 + 6, 2}, {"extpage", at::kExtPage, 2}, {"retaddr", at::kReturn, 2}, {"N", at::kN, 1},
    {"C", at::kC, 1}, {"V", at::kV, 1}, {"Z", at::kZ, 1}, {"E", at::kE, 1}, {"USR0", at::kUsr0, 1},
    {"USR1", at::kUsr0 + 1, 1},
});
inline constexpr auto kRegisters = [] {
    std::array<decompile::Register, kWordNames.size() + kByteNames.size() + kOthers.size()> all{};
    size_t count = 0;
    for (uint16_t k = 0; k < kWordNames.size(); k++) {
        all[count++] = {kWordNames[k], uint16_t(2 * k), 2};
    }
    for (uint16_t k = 0; k < kByteNames.size(); k++) {
        all[count++] = {kByteNames[k], k, 1};
    }
    for (const decompile::Register& r : kOthers) {
        all[count++] = r;
    }
    return all;
}();
// Only a byte register lies in another one.
static_assert([] {
    for (const auto& a : kRegisters) {
        for (const auto& b : kRegisters) {
            const bool apart = a.offset + a.size <= b.offset || b.offset + b.size <= a.offset;
            if (&a != &b && !apart && !(a.offset < 0x20 && b.offset < 0x20 && a.size != b.size)) {
                return false;
            }
        }
    }
    return true;
}());

inline constexpr std::array kUserOperations{"segment"sv, "enable_interrupts"sv, "disable_interrupts"sv, "set_psw_field"sv,
                                            "idle"sv, "power_down"sv, "software_reset"sv, "service_watchdog"sv,
                                            "disable_watchdog"sv, "enable_watchdog"sv, "end_of_initialization"sv,
                                            "software_break"sv};
static_assert(kUserOperations[kSegmentOp] == "segment" && kUserOperations.size() == size_t(UserOp::SoftwareBreak) + 1 &&
              kUserOperations.back() == "software_break");

// segment(), as P-code
constexpr pcode::Varnode expand_segment(pcode::Block& out, pcode::Varnode page, pcode::Varnode offset) {
    using enum pcode::OpCode;
    const auto high = out.make(IntLeft, 4, {out.make(IntZext, 4, {page}), pcode::constant(14, 4)});
    const auto low = out.make(IntZext, 4, {out.make(IntAnd, 2, {offset, pcode::constant(0x3FFF, 2)})});
    return out.make(IntAdd, 4, {high, low});
}

inline constexpr std::array kArguments{"r8"sv, "r9"sv, "r10"sv, "r11"sv, "r12"sv};
inline constexpr std::array<decompile::RegisterPair, 4> kLongArguments{
    {{"r9", "r8"}, {"r10", "r9"}, {"r11", "r10"}, {"r12", "r11"}}};
inline constexpr std::array kPreserved{"r0"sv, "r13"sv, "r14"sv, "r15"sv, "SP"sv, "CP"sv, "DPP0"sv, "DPP1"sv, "DPP2"sv, "DPP3"sv};
inline constexpr std::array kClobbered{"r1"sv, "r2"sv, "r3"sv, "r4"sv, "r5"sv, "r6"sv, "r7"sv, "MDH"sv, "MDL"sv, "MDC"sv,
                                       "N"sv, "C"sv, "V"sv, "Z"sv, "E"sv, "extpage"sv};

// Keil's run-time library (arithmetic on longs and floats): operands in R5:R4 and R7:R6
inline constexpr std::array kLibraryArguments{"r4"sv, "r6"sv};
inline constexpr std::array<decompile::RegisterPair, 2> kLibraryLongArguments{{{"r5", "r4"}, {"r7", "r6"}}};

inline constexpr std::array<decompile::Convention, 2> kConventions{{
    {.name = "keil", .arguments = kArguments, .long_arguments = kLongArguments, .stack_words = 8, .result = "r4", .long_result = {"r5", "r4"},
     .preserved = kPreserved, .clobbered = kClobbered},
    {.name = "library", .arguments = kLibraryArguments, .long_arguments = kLibraryLongArguments, .result = "r4",
     .long_result = {"r5", "r4"}, .preserved = kPreserved, .clobbered = kClobbered},
}};
}  // namespace language

// The page pointers, for `at_entry`: the compiler takes them to be what the start-up code set.
constexpr std::array<decompile::RegisterValue, 4> page_pointers(const LiftContext& context) {
    return {{{"DPP0", context.dpp[0]}, {"DPP1", context.dpp[1]}, {"DPP2", context.dpp[2]}, {"DPP3", context.dpp[3]}}};
}

// `volatile_ranges`: where the chip has registers.
constexpr decompile::Language keil_language(std::string_view name, std::span<const decompile::Range> volatile_ranges,
                                            std::span<const decompile::RegisterValue> at_entry = {}) {
    return {.name = name,
            .alignment = 2,
            .registers = language::kRegisters,
            .user_operations = language::kUserOperations,
            .volatile_ranges = volatile_ranges,
            .chip_registers = {},
            .segment = language::kUserOperations[kSegmentOp],
            .expand_segment = language::expand_segment,
            .near_page = "DPP2",
            .at_entry = at_entry,
            .program_counter = "IP",
            .stack_pointer = "r0",
            .system_stack = "SP",
            .return_address = "retaddr",
            .conventions = language::kConventions};
}
static_assert(decompile::names_registers_only(keil_language("", {})));

}  // namespace sim::c166
