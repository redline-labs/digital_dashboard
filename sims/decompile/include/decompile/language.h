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

struct RegisterValue {
    std::string_view name;
    uint16_t value;
};

struct Range {  // of addresses, both ends included
    uint32_t first;
    uint32_t last;
};

struct RegisterPair {
    std::string_view high;
    std::string_view low;
};

// Where a function takes its arguments and leaves its result, and what it may change.
struct Convention {
    std::string_view name;  // as a prototype gives it: "library float f(float a)"
    std::span<const std::string_view> arguments;
    std::span<const RegisterPair> long_arguments;
    // How many words of the stack follow the last register as if they were registers too, so that a long can have its low
    // half there and its high half on the stack. Zero if such a long is all on the stack.
    uint8_t stack_words = 0;
    std::string_view result;
    RegisterPair long_result;
    std::span<const std::string_view> preserved;
    std::span<const std::string_view> clobbered;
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
    // The register with a near pointer's page. With one named, half a far pointer is still a pointer to its struct.
    std::string_view near_page;
    // What registers hold wherever a function starts
    std::span<const RegisterValue> at_entry;

    std::string_view program_counter;
    std::string_view stack_pointer;   // where the compiler keeps variables
    std::string_view system_stack;    // where it saves registers, if that is another
    std::string_view return_address;

    // the calling conventions; the first is that of a function of which nothing is said
    std::span<const Convention> conventions;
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
    for (const Convention& c : l.conventions) {
        for (const RegisterPair& p : c.long_arguments) {
            if (!known(p.high) || !known(p.low)) {
                return false;
            }
        }
        if (!all_known(c.arguments) || !all_known(c.preserved) || !all_known(c.clobbered) || !known(c.result) ||
            !known(c.long_result.high) || !known(c.long_result.low)) {
            return false;
        }
    }
    for (const Register& r : l.registers) {
        if (!known(r.name)) {
            return false;
        }
    }
    for (const RegisterValue& r : l.at_entry) {
        if (!known(r.name)) {
            return false;
        }
    }
    return !l.conventions.empty() && known(l.program_counter) && known(l.near_page) &&
           known(l.stack_pointer) && known(l.system_stack) &&
           known(l.return_address);
}

}  // namespace sim::decompile
