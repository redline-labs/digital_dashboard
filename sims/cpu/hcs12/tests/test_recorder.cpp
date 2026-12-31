// What a recorder is told of a program, on every engine; tools/engine_diff holds a recorded run to an unrecorded one.
#include <algorithm>
#include <initializer_list>
#include <vector>

#include "hcs12/machine.h"
#include "hcs12/recorder.h"
#include "mctest/test.h"

using namespace sim::hcs12;
using sim::common::Profile;

namespace {

constexpr uint16_t kMain = 0xC000, kSub = 0xC100, kStackTop = 0x3C00, kData = 0x3D00;

struct Bench {
    Machine m;
    Recorder recorder{kStackTop};

    explicit Bench(CpuEngine engine) : m(MachineConfig{.engine = engine}) {
        m.mem.add_ram(0x3800, 0x800);
        m.mem.add_flash(0xC000, 0x4000);
        code(0xFFF2, {0xC2, 0x00});
        code(0xFFF6, {0xC2, 0x00});
        code(0xC200, {0x0B});  // RTI
    }
    void code(uint16_t at, std::initializer_list<uint8_t> bytes) {
        for (const uint8_t b : bytes) {
            m.poke(at++, b);
        }
    }
    Profile run() {
        m.cpu.pc = kMain;
        m.cpu.sp = kStackTop;
        m.record(&recorder);
        m.run_until(m.now() + 500);
        m.record(nullptr);
        return recorder.profile();
    }
};

template <class Test>
void on_every_engine(Test test) {
    for (const CpuEngine engine : {CpuEngine::Interpreter, CpuEngine::Block, CpuEngine::Jit}) {
        Bench b(engine);
        test(b);
    }
}

const Profile::Instruction* at(const Profile& p, uint32_t address) {
    const auto it = std::ranges::find(p.instructions, address, &Profile::Instruction::at);
    return it != p.instructions.end() ? &*it : nullptr;
}

}  // namespace

TEST(what_ran_and_which_way_it_went) {
    on_every_engine([](Bench& b) {
        b.code(kMain, {0x86, 3,               // 0  LDAA #3
                       0x43, 0x26, 0xFD,      // 2  DECA; BNE: twice of three
                       0x04, 0x40, 1,         // 5  TBEQ A,over: always
                       0xA7,                  // 8  NOP, never
                       0x20, 0xFE});          // 9  over: BRA *
        const Profile p = b.run();
        CHECK(at(p, kMain) != nullptr && at(p, kMain)->count == 1 && !at(p, kMain)->conditional);
        CHECK(at(p, kMain + 2) != nullptr && at(p, kMain + 2)->count == 3);
        const auto* const loop = at(p, kMain + 3);
        CHECK(loop != nullptr && loop->conditional && loop->count == 3 && loop->taken == 2);
        const auto* const always = at(p, kMain + 5);
        CHECK(always != nullptr && always->conditional && always->count == 1 && always->taken == 1);
        CHECK(at(p, kMain + 8) == nullptr);
        CHECK(at(p, kMain + 9) != nullptr && !at(p, kMain + 9)->conditional);
        CHECK_EQ(b.recorder.instructions(), p.instructions.size());
    });
}

TEST(where_calls_and_jumps_go_that_the_code_does_not_say) {
    on_every_engine([](Bench& b) {
        b.code(kMain, {0xCE, 0xC1, 0x00,                    // 0  LDX #C100
                       0x15, 0x00,                          // 3  JSR 0,X
                       0x16, 0xC1, 0x00,                    // 5  JSR C100
                       0x15, 0xFB, 0x00, 0x04,              // 8  JSR [C010,PC]
                       0x34, 0x3D});                        // 12 PSHX; RTS: a call by a return
        b.code(kMain + 16, {0xC1, 0x10});
        b.code(kSub, {0x3D});                               // RTS
        b.code(kSub + 16, {0xCE, 0xC1, 0x20, 0x34, 0x31, 0x05, 0x40});  // LDX #C120; PSHX; PULY; JMP 0,Y
        b.code(kSub + 32, {0x20, 0xFE});
        const Profile p = b.run();
        const std::vector<Profile::Branch> expected{
            {Profile::Way::Call, kMain + 3, kSub, 1},
            {Profile::Way::Call, kMain + 8, kSub + 16, 1},
            {Profile::Way::Jump, kSub + 21, kSub + 32, 1},
        };
        CHECK(p.branches == expected);  // and not the RTS, which goes back to a call
        const std::vector<Profile::Access> pointer{{kMain + 8, kMain + 16, 2, false, 1}};
        CHECK(p.accesses == pointer);
    });
    on_every_engine([](Bench& b) {
        b.code(kMain, {0x05, 0xC0, 0xCE, 0xC1, 0x00, 0x34, 0x3D});  // JMP 0,PC; LDX #C100; PSHX; RTS
        b.code(kSub, {0x20, 0xFE});
        CHECK(b.run().branches == (std::vector<Profile::Branch>{{Profile::Way::Return, kMain + 6, kSub, 1}}));
    });
}

TEST(a_return_by_a_jump_is_one) {
    on_every_engine([](Bench& b) {
        b.code(kMain, {0x16, 0xC1, 0x00, 0x20, 0xFE});  // JSR C100; BRA *
        b.code(kSub, {0x31, 0x05, 0x40});               // PULY; JMP 0,Y
        CHECK(b.run().branches.empty());
    });
}

TEST(what_uses_which_memory) {
    on_every_engine([](Bench& b) {
        b.code(kMain, {0xCE, 0x3D, 0x00,                    // 0  LDX #3D00
                       0xCC, 0x12, 0x34,                    // 3  LDD #1234
                       0x6C, 0x30,                          // 6  STD 1,X+: 3D00, and X is 3D01
                       0xA6, 0x00,                          // 8  LDAA 0,X: 3D01
                       0x18, 0x05, 0x00, 0x3D, 0x02,        // 10 MOVW 0,X,3D02
                       0x18, 0x12, 0x3D, 0x10,              // 15 EMACS 3D10
                       0x72, 0x3D, 0x05,                    // 19 INC 3D05
                       0x20, 0xFE});
        b.m.cpu.y = kData + 8;
        const Profile p = b.run();
        const std::vector<Profile::Access> expected{
            {kMain + 6, kData, 2, true, 1},
            {kMain + 8, kData + 1, 1, false, 1},
            {kMain + 10, kData + 1, 2, false, 1},
            {kMain + 10, kData + 2, 2, true, 1},
            {kMain + 15, kData + 1, 2, false, 1},
            {kMain + 15, kData + 8, 2, false, 1},
            {kMain + 15, kData + 16, 4, false, 1},
            {kMain + 15, kData + 16, 4, true, 1},
            {kMain + 19, kData + 5, 1, false, 1},
            {kMain + 19, kData + 5, 1, true, 1},
        };
        CHECK(p.accesses == expected);
        b.recorder.clear();
        CHECK(b.recorder.profile() == Profile{});
    });
}

TEST(what_is_on_the_stack_is_not_recorded) {
    on_every_engine([](Bench& b) {
        b.code(kMain, {0x34, 0x6C, 0x80, 0xEE, 0x80,        // PSHX; STD 0,SP; LDX 0,SP
                       0x1A, 0x80, 0xEC, 0x00,              // LEAX 0,SP; LDD 0,X: by another register
                       0x18, 0x05, 0xB1, 0x3D, 0x00,        // 9  MOVW 2,SP+,3D00: off the stack into a variable
                       0x3F,                                // SWI, and its RTI
                       0x07, 0,                             // BSR
                       0x7A, 0x3B, 0x00,                    // 17 STAA 3B00: below SP
                       0x20, 0xFE});
        const Profile p = b.run();
        std::vector<std::pair<uint32_t, uint32_t>> used;
        for (const Profile::Access& a : p.accesses) {
            used.emplace_back(a.from, a.to);
        }
        // (the SWI reads its vector)
        CHECK(used == (std::vector<std::pair<uint32_t, uint32_t>>{
                          {kMain + 9, kData}, {kMain + 14, 0xFFF6}, {kMain + 17, 0x3B00}}));
    });
}
