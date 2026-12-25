// A processor and its compiler's conventions as the decompiler needs to know them, for a core to define in constexpr
// tables. In Ghidra these are a .slaspec's definitions, a .pspec and a .cspec; here there are no such files.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "common/pcode.h"

namespace sim::decompile {

struct Register {
    std::string_view name;
    uint16_t offset;  // in the register space
    uint8_t size;
};

struct Range {  // of addresses, both ends included
    uint32_t first;
    uint32_t last;
};

struct RegisterPair {
    std::string_view high;
    std::string_view low;
};

// Little-endian, integers and near pointers of 16 bits, longs and pointers of 32.
struct Language {
    std::string_view name;
    uint8_t alignment;  // of instructions
    std::span<const Register> registers;
    // what a pcode CallOther names, by its number
    std::span<const std::string_view> user_operations;
    std::span<const Range> volatile_ranges;

    // The user operation that makes an address of a page and an offset, both words, and what it is in P-code.
    std::string_view segment;
    pcode::Varnode (*expand_segment)(pcode::Block&, pcode::Varnode page, pcode::Varnode offset);

    std::string_view program_counter;
    std::string_view stack_pointer;   // where the compiler keeps variables
    std::string_view system_stack;    // where it saves registers, if that is another
    std::string_view return_address;

    // the calling convention
    std::span<const std::string_view> arguments;
    std::span<const RegisterPair> long_arguments;
    std::string_view result;
    RegisterPair long_result;
    std::span<const std::string_view> preserved;
    std::span<const std::string_view> clobbered;
};

// A register the convention names has to be one, once.
constexpr bool names_registers_only(const Language& l) {
    const auto known = [&l](std::string_view name) {
        int found = 0;
        for (const Register& r : l.registers) {
            found += r.name == name ? 1 : 0;
        }
        return found == 1;
    };
    const auto all_known = [&known](std::span<const std::string_view> names) {
        for (const std::string_view name : names) {
            if (!known(name)) {
                return false;
            }
        }
        return true;
    };
    for (const RegisterPair& p : l.long_arguments) {
        if (!known(p.high) || !known(p.low)) {
            return false;
        }
    }
    for (const Register& r : l.registers) {
        if (!known(r.name)) {
            return false;
        }
    }
    return all_known(l.arguments) && all_known(l.preserved) && all_known(l.clobbered) && known(l.result) &&
           known(l.long_result.high) && known(l.long_result.low) && known(l.program_counter) &&
           known(l.stack_pointer) && known(l.system_stack) && known(l.return_address);
}

}  // namespace sim::decompile
