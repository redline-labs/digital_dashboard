// A core's registers as a constexpr table: how a debugger lists each, reads it and writes it by name. The same idea as a
// board's signals (common/signal.h).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "common/signal.h"

namespace sim::common {

// `File` has the registers: a machine, or one core of several. `which` is handed to the functions, so that a row of like
// registers shares them.
template <class File>
struct Register {
    std::string_view name;
    uint64_t (*read)(File& file, size_t which) = nullptr;
    void (*write)(File& file, size_t which, uint64_t value) = nullptr;  // null: it can only be read
    size_t which = 0;
    bool listed = true;  // false: read by name alone, as another name or a part of one that is listed
    bool flag = false;   // listed as true or false
    bool (*present)(const File& file) = nullptr;  // null: always
};

// `names` must outlive the table, as a constexpr array does.
template <class File, size_t N>
constexpr std::array<Register<File>, N> register_row(const std::array<IndexedName, N>& names,
                                                     uint64_t (*read)(File&, size_t),
                                                     void (*write)(File&, size_t, uint64_t), bool listed = true) {
    std::array<Register<File>, N> out{};
    for (size_t k = 0; k < N; k++) {
        out[k] = {.name = names[k].view(), .read = read, .write = write, .which = k, .listed = listed};
    }
    return out;
}

// Every name is there once and can be read.
template <class File, size_t N>
constexpr bool registers_are_sound(const std::array<Register<File>, N>& table) {
    for (size_t k = 0; k < N; k++) {
        if (table[k].name.empty() || table[k].read == nullptr) {
            return false;
        }
        for (size_t other = 0; other < k; other++) {
            if (table[other].name == table[k].name) {
                return false;
            }
        }
    }
    return true;
}

// Null if there is no such register, or the core has none just now.
template <class File>
const Register<File>* find_register(std::span<const Register<File>> table, const File& file, std::string_view name) {
    for (const Register<File>& r : table) {
        if (r.name == name) {
            return r.present == nullptr || r.present(file) ? &r : nullptr;
        }
    }
    return nullptr;
}

}  // namespace sim::common
