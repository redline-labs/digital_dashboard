// A processor and its compiler's conventions as the decompiler needs to know them, for a core to define in constexpr
// tables. In Ghidra these are a .slaspec's definitions, a .pspec and a .cspec; here there are no such files.
#pragma once

#include <array>
#include <bit>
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
    uint32_t value;
};

struct Range {  // of addresses, both ends included
    uint32_t first;
    uint32_t last;
    bool operator==(const Range&) const = default;
};

// A register of the chip in memory, under the name its manual has for it: of 1, 2 or 4 bytes
struct ChipRegister {
    std::string_view name;
    uint32_t address;
    uint8_t size;
    constexpr std::string_view type() const { return size == 1 ? "uint8_t" : size == 2 ? "uint16_t" : "uint32_t"; }
};

struct RegisterPair {
    std::string_view high;
    std::string_view low;
};

// Where a function takes its arguments and leaves its result, and what it may change.
struct Convention {
    std::string_view name;  // as a prototype gives it: "library float f(float a)"
    // The places below are given out from the last argument to the first: the compiler pushed them as they came, and kept
    // the last in a register.
    bool from_the_last = false;
    std::span<const std::string_view> arguments;
    std::span<const RegisterPair> long_arguments;
    // Of a float and of a double, if there are registers for those alone: one of the latter may be two of the former.
    std::span<const std::string_view> float_arguments{};
    std::span<const std::string_view> double_arguments{};
    // How many ints of the stack follow the last register as if they were registers too, so that a long can have its low
    // half there and its high half on the stack. Zero if such a long is all on the stack.
    uint8_t stack_words = 0;
    // How far from the stack pointer, as a function finds it, its first argument on the stack is. Not zero if the return
    // address is there too and the stack pointer is at the first free byte: a function's own.
    uint8_t stack_arguments = 0;
    // What a call leaves on that stack for the function to take off: the return address, if it is there. The P-code of a
    // call moves the stack pointer by as much, and that of a return does not.
    uint8_t pushed_by_call = 0;
    std::string_view result;
    RegisterPair long_result{};  // empty: none in registers
    std::string_view float_result{};
    std::string_view double_result{};
    std::span<const std::string_view> preserved;
    std::span<const std::string_view> clobbered;
};

// An int is as wide as a register that an argument goes in, or two; a long is of 32 bits, a long long of 64.
struct Language {
    std::string_view name;
    std::endian order = std::endian::little;
    uint8_t alignment;  // of instructions
    uint8_t pointer_size = 4;    // of a pointer that is declared: 4 for a far one, 2 for a near one
    uint8_t code_pointer_tag = 0;  // the low bits of a pointer to code that are not its address (Program::code_at)
    uint8_t int_size = 2;        // 2, with near pointers of 16 bits and far ones of 32, or 4
    uint8_t double_size = 4;
    uint8_t data_alignment = 2;  // the most that anything has in a struct
    uint8_t register_size = 2;   // of the widest that is not a pair of others: a debugger knows no pairs
    std::span<const Register> registers;
    // what a pcode CallOther names, by its number
    std::span<const std::string_view> user_operations;
    std::span<const Range> volatile_ranges;
    std::span<const ChipRegister> chip_registers;  // none lies in another
    // Where a near constant that something is added to is the start of a table. Outside of it, and by default anywhere,
    // it is one only if something has been declared there.
    Range tables{1, 0};

    // The user operation that makes an address of a page and an offset, both words, and what it is in P-code. Without
    // one, all of memory is the 64 KB that a near pointer reaches.
    std::string_view segment{};
    pcode::Varnode (*expand_segment)(pcode::Block&, pcode::Varnode page, pcode::Varnode offset) = nullptr;
    // The register with a near pointer's page. With one named, half a far pointer is still a pointer to its struct.
    std::string_view near_page{};
    // What registers hold wherever a function starts
    std::span<const RegisterValue> at_entry;

    std::string_view program_counter;
    std::string_view stack_pointer;   // where the compiler keeps variables
    // How far the P-code's stack pointer is above the register of that name. One where that is at the first free byte and
    // words are pushed: the decompiler counts from it, and does well with no word that starts below zero and ends above.
    uint8_t stack_pointer_above = 0;
    std::string_view system_stack;    // where it saves registers, if that is another; else empty
    std::string_view return_address;

    // the calling conventions; the first is that of a function of which nothing is said (Program::convention_of)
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
        const bool long_result = c.long_result.high.empty() ? c.long_result.low.empty()
                                                            : known(c.long_result.high) && known(c.long_result.low);
        if (!all_known(c.arguments) || !all_known(c.preserved) || !all_known(c.clobbered) || !known(c.result) || !long_result) {
            return false;
        }
        const bool floats = c.float_arguments.empty() ? c.float_result.empty() && c.double_result.empty()
                                                      : known(c.float_result) && known(c.double_result);
        if (!floats || !all_known(c.float_arguments) || !all_known(c.double_arguments)) {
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
    return !l.conventions.empty() && known(l.program_counter) && l.segment.empty() == l.near_page.empty() &&
           (l.near_page.empty() || known(l.near_page)) &&
           known(l.stack_pointer) && (l.system_stack.empty() || known(l.system_stack)) &&
           known(l.return_address);
}

}  // namespace sim::decompile
