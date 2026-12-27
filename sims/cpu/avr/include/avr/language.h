// The AVR and avr-gcc's conventions on it, for the decompiler (sims/decompile). The registers are where lift.h has them.
//
// avr-gcc: arguments from r25:r24 down to r9:r8, each in as many pairs as it needs with its low byte in the lowest (a
// byte is in the even one), the rest on the stack; results in r24, r25:r24 or r25 to r22. r18 to r27, r30, r31, r0 and
// T are the callee's to change; r1 is zero between functions. Variables on the stack are at Y, which a function that
// has some copies SP into.
#pragma once

#include <array>
#include <string_view>

#include "avr/lift.h"
#include "decompile/language.h"

namespace sim::avr {

namespace language {
using namespace std::string_view_literals;
namespace at = pcode_register;

inline constexpr std::array<std::string_view, 32> kByteNames{
    "r0",  "r1",  "r2",  "r3",  "r4",  "r5",  "r6",  "r7",  "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15",
    "r16", "r17", "r18", "r19", "r20", "r21", "r22", "r23", "r24", "r25", "r26", "r27", "r28", "r29", "r30", "r31"};
inline constexpr std::array<std::string_view, 16> kPairNames{
    "r1r0",   "r3r2",   "r5r4",   "r7r6",   "r9r8",   "r11r10", "r13r12", "r15r14",
    "r17r16", "r19r18", "r21r20", "r23r22", "r25r24", "X",      "Y",      "Z"};
inline constexpr auto kOthers = std::to_array<decompile::Register>({
    {"SP", at::kSp, 2}, {"PC", at::kPc, 2}, {"datapage", at::kDataPage, 2}, {"retaddr", at::kReturn, 2},
    {"CF", at::kFlags, 1}, {"ZF", at::kFlags + 1, 1}, {"NF", at::kFlags + 2, 1}, {"VF", at::kFlags + 3, 1},
    {"SF", at::kFlags + 4, 1}, {"HF", at::kFlags + 5, 1}, {"TF", at::kFlags + 6, 1},
});
inline constexpr auto kRegisters = [] {
    std::array<decompile::Register, kByteNames.size() + kPairNames.size() + kOthers.size()> all{};
    size_t count = 0;
    for (uint16_t k = 0; k < kPairNames.size(); k++) {
        all[count++] = {kPairNames[k], uint16_t(2 * k), 2};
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

inline constexpr std::array kUserOperations{"segment"sv, "enable_interrupts"sv, "disable_interrupts"sv,
                                            "interrupts_enabled"sv, "read_status"sv, "write_status"sv, "sleep"sv,
                                            "breakpoint"sv, "reset_watchdog"sv, "store_flash"sv};
static_assert(kUserOperations[kSegmentOp] == "segment" && kUserOperations.size() == size_t(UserOp::StoreFlash) + 1 &&
              kUserOperations.back() == "store_flash");

// segment(), as P-code
constexpr pcode::Varnode expand_segment(pcode::Block& out, pcode::Varnode page, pcode::Varnode offset) {
    using enum pcode::OpCode;
    const auto high = out.make(IntLeft, 4, {out.make(IntZext, 4, {page}), pcode::constant(16, 4)});
    return out.make(IntAdd, 4, {high, out.make(IntZext, 4, {offset})});
}

inline constexpr std::array kArguments{"r25r24"sv, "r23r22"sv, "r21r20"sv, "r19r18"sv, "r17r16"sv,
                                       "r15r14"sv, "r13r12"sv, "r11r10"sv, "r9r8"sv};
inline constexpr std::array<decompile::RegisterPair, 8> kLongArguments{
    {{"r25r24", "r23r22"}, {"r23r22", "r21r20"}, {"r21r20", "r19r18"}, {"r19r18", "r17r16"},
     {"r17r16", "r15r14"}, {"r15r14", "r13r12"}, {"r13r12", "r11r10"}, {"r11r10", "r9r8"}}};
// (by the byte, for they are saved so, and by the pair, for they are used so)
inline constexpr std::array kPreserved{"r3r2"sv, "r5r4"sv, "r7r6"sv, "r9r8"sv, "r11r10"sv, "r13r12"sv, "r15r14"sv,
                                       "r17r16"sv, "Y"sv, "r1"sv, "r2"sv, "r3"sv, "r4"sv, "r5"sv, "r6"sv, "r7"sv, "r8"sv, "r9"sv, "r10"sv,
                                       "r11"sv, "r12"sv, "r13"sv, "r14"sv, "r15"sv, "r16"sv, "r17"sv, "r28"sv, "r29"sv,
                                       "SP"sv, "datapage"sv};
inline constexpr std::array kClobbered{"r0"sv, "r19r18"sv, "r21r20"sv, "r23r22"sv, "r25r24"sv, "X"sv, "Z"sv, "CF"sv,
                                       "ZF"sv, "NF"sv, "VF"sv, "SF"sv, "HF"sv, "TF"sv};

inline constexpr std::array<decompile::Convention, 1> kConventions{{
    // (SP is at the free byte below the return address)
    {.name = "gcc", .arguments = kArguments, .long_arguments = kLongArguments, .stack_arguments = 3, .pushed_by_call = 2,
     .result = "r25r24",
     .long_result = {"r25r24", "r23r22"}, .preserved = kPreserved, .clobbered = kClobbered},
}};

inline constexpr std::array<decompile::RegisterValue, 2> kAtEntry{{{"datapage", kDataPage}, {"r1", 0}}};
}  // namespace language

// What differs between chips, its addresses from kDataBase up.
struct Chip {
    std::span<const decompile::Range> volatile_ranges;
    std::span<const decompile::ChipRegister> registers;
    decompile::Range ram;
};
constexpr decompile::Language gcc_language(std::string_view name, const Chip& chip) {
    return {.name = name,
            .alignment = 2,
            .pointer_size = 2,
            .data_alignment = 1,
            .register_size = 1,
            .registers = language::kRegisters,
            .user_operations = language::kUserOperations,
            .volatile_ranges = chip.volatile_ranges,
            .chip_registers = chip.registers,
            .tables = chip.ram,
            .segment = language::kUserOperations[kSegmentOp],
            .expand_segment = language::expand_segment,
            .near_page = "datapage",
            .at_entry = language::kAtEntry,
            .program_counter = "PC",
            .stack_pointer = "SP",
            .system_stack = {},
            .return_address = "retaddr",
            .conventions = language::kConventions};
}
static_assert(decompile::names_registers_only(gcc_language("", {{}, {}, {1, 0}})));

}  // namespace sim::avr
