// What the program's instructions say of themselves, kept as the decompiler asks for them: its own account of a function
// is of the C it makes, not of the code.
#pragma once

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "common/pcode.h"
#include "decompile/decompiler.h"

namespace sim::decompile {

struct Fetched {
    uint32_t length = 0;
    struct Access {
        Reference::Kind kind{};
        uint32_t to = 0;
        uint32_t size = 0;
    };
    std::vector<Access> accesses;
    struct Bytes {  // of the register space
        uint32_t first = 0;
        uint32_t last = 0;
        bool overlaps(const Bytes& other) const { return first <= other.last && other.first <= last; }
    };
    std::vector<Bytes> registers;  // that it changes
    // Where a byte's value comes from: a register as it was before, or what the instruction worked out and first put
    // into that temporary or register.
    struct Origin {
        enum class Kind : uint8_t { Before, Temporary, Made };
        Kind kind{};
        uint32_t offset = 0;
        auto operator<=>(const Origin&) const = default;
    };
    std::map<uint32_t, Origin> after;        // a register's byte that it changes, once it is done
    std::map<uint32_t, Origin> temporaries;  // a temporary's byte
    bool calls = false;
    bool calls_a_pointer = false;
    std::optional<uint32_t> calls_to;
    std::vector<uint32_t> jumps;         // where it can go, if that is not through a pointer
    bool goes_on = true;                 // to the next instruction
    std::optional<int32_t> moves_stack;  // what it adds to the stack pointer; none: something that is not known here
};

// `stack` is the stack pointer's place; what a call pushed onto that stack is gone when it is back.
Fetched fetched_from(uint32_t length, const pcode::Block& meaning, const Fetched::Bytes& stack, int32_t pushed_by_call);

using Code = std::map<uint32_t, Fetched>;  // by address
using Jumps = std::set<std::pair<uint32_t, uint32_t>>;  // from, to

}  // namespace sim::decompile
