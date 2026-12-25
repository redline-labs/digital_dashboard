// What a firmware did while it was watched: which instructions ran, which way its conditional ones went, where the calls
// and jumps went whose targets are not in the code, and which memory it used from where. Reading the code cannot tell
// the last two when a pointer decides them.
//
// A core records it in whatever way is fast there and hands it over as this; `sim study` reads it (study/runs.h).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sim::common {

struct Profile {
    std::string board;
    std::string firmware;  // a hash of its code: what is recorded here means nothing for any other

    struct Instruction {
        uint32_t at = 0;
        uint64_t count = 0;
        bool conditional = false;
        uint64_t taken = 0;  // of `count`, for one that is
        bool operator==(const Instruction&) const = default;
    };
    enum class Way : uint8_t {
        Call,    // through a register
        Jump,    // through a register: a table of jumps, or a call that does not come back here
        Return,  // a return to where nothing called from: code that calls or switches by pushing an address
    };
    struct Branch {
        Way way{};
        uint32_t from = 0;
        uint32_t to = 0;
        uint64_t count = 0;
        bool operator==(const Branch&) const = default;
    };
    struct Access {
        uint32_t from = 0;  // the instruction
        uint32_t to = 0;
        uint8_t size = 0;
        bool write = false;
        uint64_t count = 0;
        bool operator==(const Access&) const = default;
    };
    struct Move {  // by the hardware, on a peripheral's request: no instruction does it
        uint32_t from = 0;
        uint32_t to = 0;
        uint8_t size = 0;
        uint64_t count = 0;
        bool operator==(const Move&) const = default;
    };
    // each in order of address, and each thing once
    std::vector<Instruction> instructions;
    std::vector<Branch> branches;
    std::vector<Access> accesses;
    std::vector<Move> moves;

    bool operator==(const Profile&) const = default;
};

// As text, a line for each thing:
//   sim-profile 1 BOARD FIRMWARE
//   I AT COUNT | C AT COUNT TAKEN | B call|jump|return FROM TO COUNT | R|W|M FROM TO SIZE COUNT    (addresses in hex)
std::string to_text(const Profile& profile);
// Throws std::runtime_error naming the line that is not that.
Profile profile_from_text(std::string_view text);

}  // namespace sim::common
