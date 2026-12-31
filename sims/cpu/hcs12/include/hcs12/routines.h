// The routines of CodeWarrior's run-time library that a prototype cannot describe, for they leave their result in the
// flags, take X:Y, or go on somewhere else than behind the call. A call of one is given to the decompiler as what the
// routine does.
//
// None is known by its code, but by what it does: it is run on the interpreter, and so is the P-code here.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

#include "common/pcode.h"
#include "hcs12/lift.h"

namespace sim::hcs12 {

struct Routine {
    enum class Takes : uint8_t { Numbers, PointerInX, PointerInY, ShiftInB };
    std::string_view name;
    Takes takes = Takes::Numbers;
    void (*does)(PcodeDomain& d);  // from the call's own SP to that behind it
    // What it leaves for its caller beside memory; nothing else is compared
    bool d = false, flags = false;
};

using ReadByte = std::function<uint8_t(uint16_t)>;

// The one that the function at `address` is, if it is one.
const Routine* routine_at(uint16_t address, const ReadByte& read);

// Whether the function there goes on by a table behind the call: the number of cases, the way to the default, then to each
// case, in bytes from behind the first two of them. The case is in D.
bool switches_by_bytes(uint16_t address, const ReadByte& read);
// Such a call with its table at `table`.
pcode::Block lift_switch(uint16_t table, const ReadByte& read);

}  // namespace sim::hcs12
