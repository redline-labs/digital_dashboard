// What a recorder is told of a program, on every engine; tools/engine_diff holds a recorded run to an unrecorded one.
#include <algorithm>
#include <initializer_list>
#include <vector>

#include "c166/machine.h"
#include "c166/recorder.h"
#include "mctest/test.h"

using namespace sim::c166;
using sim::common::Profile;

namespace {

constexpr uint32_t kMain = 0xC0'0400, kSub = 0xC0'0600, kTable = 0xC0'0700;
constexpr uint16_t kStay = 0xFF0D;  // JMPR cc_UC, $

struct Bench {
    Machine m;
    Recorder recorder;

    explicit Bench(Engine engine) : m(MachineConfig{.engine = engine, .jit_threshold = 1}) {
        code(kFlashBase, {0x00EA, 0x0400});  // JMPA cc_UC, main
    }
    void code(uint32_t address, std::initializer_list<uint16_t> words) {
        std::vector<uint8_t> bytes;
        for (const uint16_t w : words) {
            bytes.push_back(uint8_t(w));
            bytes.push_back(uint8_t(w >> 8));
        }
        m.load_flash(address, bytes);
    }
    Profile run() {
        m.reset();
        m.record(&recorder);
        m.run_until(m.now() + 500);
        m.record(nullptr);
        return recorder.profile();
    }
};

template <class Test>
void on_every_engine(Test test) {
    for (const Engine engine : {Engine::Interpreter, Engine::Block, Engine::Jit}) {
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
        b.code(kMain, {0xF1E6, 0x0003,   // MOV R1, #3
                       0x1128,           // SUB R1, #1
                       0xFE3D,           // JMPR cc_NZ, -2: twice of three
                       0x012D,           // JMPR cc_Z, +1: always
                       0x00CC, kStay});  // NOP, never; JMPR cc_UC, $
        const Profile p = b.run();
        CHECK(at(p, kMain) != nullptr && at(p, kMain)->count == 1 && !at(p, kMain)->conditional);
        CHECK(at(p, kMain + 4) != nullptr && at(p, kMain + 4)->count == 3);
        const auto* const loop = at(p, kMain + 6);
        CHECK(loop != nullptr && loop->conditional && loop->count == 3 && loop->taken == 2);
        const auto* const always = at(p, kMain + 8);
        CHECK(always != nullptr && always->conditional && always->count == 1 && always->taken == 1);
        CHECK(at(p, kMain + 10) == nullptr);
        CHECK_EQ(b.recorder.instructions(), p.instructions.size());
        CHECK(std::ranges::is_sorted(p.instructions, {}, &Profile::Instruction::at));
    });
}

TEST(where_calls_and_jumps_through_a_register_go) {
    on_every_engine([](Bench& b) {
        b.code(kMain, {0xF1E6, 0x0600, 0x01AB,  // MOV R1, #600h; CALLI cc_UC, [R1]
                       // MOV R2, #C0h; MOV R3, #700h; PUSH R2; PUSH R3; RETS: how compilers call through a far pointer
                       0xF2E6, 0x00C0, 0xF3E6, 0x0700, 0xF2EC, 0xF3EC, 0x00DB});
        b.code(kSub, {0x00CB});             // RET
        b.code(kTable, {0xF4E6, 0x0720, 0x049C, kStay});  // MOV R4, #720h; JMPI cc_UC, [R4]
        b.code(kTable + 0x20, {kStay});
        const Profile p = b.run();
        const std::vector<Profile::Branch> expected{
            {Profile::Way::Call, kMain + 4, kSub, 1},
            {Profile::Way::Return, kMain + 18, kTable, 1},
            {Profile::Way::Jump, kTable + 4, kTable + 0x20, 1},
        };
        CHECK(p.branches == expected);  // and not the RET, which goes back to a call
    });
}

TEST(what_uses_which_memory) {
    on_every_engine([](Bench& b) {
        b.code(kMain, {0xF1E6, 0xD000,           // MOV R1, #D000h
                       0xF2E6, 0x1234,           // MOV R2, #1234h
                       0x21B8,                   // MOV [R1], R2
                       0xF4F3, 0xD001,           // MOVB RL2, D001h
                       0xF0E6, 0xD100,           // MOV R0, #D100h: the compiler's stack
                       0x20B8,                   // MOV [R0], R2
                       0x20A8,                   // MOV R2, [R0]
                       0xF2EC, 0xF2FC,           // PUSH R2; POP R2
                       0x21A8, 0x21A8,           // MOV R2, [R1], twice
                       kStay});
        const Profile p = b.run();
        const std::vector<Profile::Access> expected{
            {kMain + 8, 0xD000, 2, true, 1},
            {kMain + 10, 0xD001, 1, false, 1},
            {kMain + 26, 0xD000, 2, false, 1},
            {kMain + 28, 0xD000, 2, false, 1},
        };
        CHECK(p.accesses == expected);
        CHECK_EQ(b.m.cpu().r[2], 0x1234);
        b.recorder.clear();
        CHECK(b.recorder.profile() == Profile{});
    });
}

TEST(an_instruction_that_uses_many_places) {
    on_every_engine([](Bench& b) {
        b.code(kMain, {0xF1E6, 0xD000,          // MOV R1, #D000h
                       0xF3E6, 0x0004,          // MOV R3, #4
                       0x2198, 0x3128, 0xFD3D,  // MOV R2, [R1+]; SUB R3, #1; JMPR cc_NZ, -3
                       kStay});
        const Profile p = b.run();
        const auto of = [&](uint32_t address) {
            return std::ranges::count_if(p.accesses, [&](const auto& a) {
                return a.from == kMain + 8 && a.to == address && a.count == 1 && !a.write && a.size == 2;
            });
        };
        CHECK(of(0xD000) == 1 && of(0xD002) == 1 && of(0xD004) == 1 && of(0xD006) == 1 && of(0xD008) == 0);
    });
}
