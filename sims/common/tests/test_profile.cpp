// A profile as text and back, and what is not one.
#include <stdexcept>
#include <string>

#include "common/profile.h"
#include "mctest/test.h"

using sim::common::Profile;

namespace {

Profile example() {
    Profile p{.board = "box", .firmware = "abc", .instructions = {}, .branches = {}, .accesses = {}, .moves = {}};
    p.instructions = {{0xC00200, 1, false, 0}, {0xC00202, 5'000'000'000, true, 0}, {0xC00204, 3, true, 3}};
    p.branches = {{Profile::Way::Call, 0xC00300, 0xC10000, 2},
                  {Profile::Way::Jump, 0xC00302, 0xC00400, 1},
                  {Profile::Way::Return, 0xC00304, 0xC00500, 7}};
    p.accesses = {{0xC00200, 0x00C85C, 2, false, 9}, {0xC00200, 0x00C85E, 1, true, 1}};
    p.moves = {{0x204880, 0x00C900, 2, 4}};
    return p;
}

std::string refusal(const std::string& text) {
    try {
        sim::common::profile_from_text(text);
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "";
}

}  // namespace

TEST(there_and_back) {
    const Profile p = example();
    CHECK(sim::common::profile_from_text(to_text(p)) == p);
}

TEST(what_is_not_a_profile_is_refused) {
    const std::string head = "sim-profile 1 box abc\n";
    CHECK_EQ(refusal(head), std::string());
    CHECK(refusal("").contains("empty"));
    CHECK(refusal("sim-profile 2 box abc\n").contains("not one of this version"));
    CHECK(refusal("R\t00001000\t00002000\tarm\n").contains("not a profile"));
    for (const char* const line :
         {"I C00200", "I C00200 1 2", "I C0020G 1", "I 1C0000200 1", "I C00200 -1", "I  1", "C C00200 1", "X C00200 1", "",
          "B hop C00200 C00300 1", "B call C00200 C00300", "R C00200 C85C 300 1", "R C00200 C85C 2 1 1 1 1", "M C00200 C85C 2"}) {
        CHECK(refusal(head + "I C00200 1\n" + line + "\n").contains("line 3"));
    }
    // cut off: its last line may have lost digits
    CHECK(refusal(head + "I C00200 12").contains("in the middle of line 2"));
}
