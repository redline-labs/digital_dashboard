// What instructions, interrupts, traps and the PEC do, by hand, the same on every engine; tools/engine_diff holds the engines to each
// other over random programs. The last tests are bugs that was found with.
#include <array>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <vector>

#include "c166/machine.h"
#include "c166/recorder.h"
#include "mctest/test.h"

using namespace sim::c166;

namespace {

constexpr std::array kEngines = {Engine::Interpreter, Engine::Block, Engine::Jit};
constexpr unsigned kNode = 0x20;
constexpr uint32_t kIc = 0xFF60, kRaise = 0xE000, kData = 0xE002;
constexpr uint32_t kMain = 0xC0'0400, kSub = 0xC0'0600, kHandler = 0xC0'0700;

constexpr auto kProbeRegisters = std::to_array<RegisterRange>({
    {kRaise, kRaise, Access::Plain, Access::Device},
    {kData, kData},
});

class Source final : public Device {
   public:
    Source() : Device("source") {
    }
    void attach(Machine& machine) override {
        Device::attach(machine);
        machine.map(0, kProbeRegisters, *this);
        machine.map_node(kNode, kIc);
    }
    void write(uint32_t, uint16_t, uint16_t) override {
        m().request(kNode);
    }
};

struct Bench {
    Machine m;

    // `threshold`: 1 translates at once; more lets the interpreter first learn which way the branches go
    explicit Bench(Engine engine, uint32_t threshold = 1) : m(MachineConfig{.engine = engine, .jit_threshold = threshold}) {
        m.add(std::make_shared<Source>());
    }
    void code(uint32_t address, std::initializer_list<uint16_t> words) {
        std::vector<uint8_t> bytes;
        for (const uint16_t w : words) {
            bytes.push_back(uint8_t(w));
            bytes.push_back(uint8_t(w >> 8));
        }
        m.load_flash(address, bytes);
    }
    void start() {
        code(kFlashBase, {0x00EA, 0x0400});  // JMPA cc_UC, main
        m.reset();
    }
    Stop run(uint64_t cycles = 500) {
        return m.run_until(m.now() + cycles);
    }
    uint16_t r(size_t n) const {
        return m.cpu().r[n];
    }
    uint16_t psw() const {
        return m.cpu().psw;
    }
};

template <class Test>
void on_every_engine(Test test) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        test(b);
    }
}

constexpr uint16_t kStay = 0xFF0D;  // JMPR cc_UC, $

}  // namespace

TEST(arithmetic_and_its_flags) {
    on_every_engine([](Bench& b) {
        b.code(kMain, {0xF1E6, 0x7FFF,  // MOV R1, #7FFFh
                       0x1108,          // ADD R1, #1        8000h: N, V, not C
                       0x12F0 & 0xFFFF, // MOV R1, R2 (R2 = 0): Z
                       0xF3E6, 0xFFFF,  // MOV R3, #FFFFh
                       0x3108,          // ADD R3, #1        0: Z, C
                       0x4018,          // ADDC R4, #0       takes the carry
                       kStay});
        b.start();
        b.run();
        CHECK_EQ(b.r(1), 0);
        CHECK_EQ(b.r(3), 0);
        CHECK_EQ(b.r(4), 1);
        CHECK_EQ(b.psw() & psw::kFlags, 0);
    });
}

TEST(multiply_divide_and_a_division_that_overflows) {
    on_every_engine([](Bench& b) {
        b.code(kMain, {0xF1E6, 0x1234, 0xF2E6, 0x0100,  // R1, R2
                       0x121B,                          // MULU R1, R2
                       0x07F2 | 0xF000, 0xFE0C,         // MOV R7, MDH
                       0xF8F2, 0xFE0E,                  // MOV R8, MDL
                       0x225B,                          // DIVU R2
                       0xF9F2, 0xFE0E,                  // MOV R9, MDL
                       0x555B,                          // DIVU R5 (0): V
                       kStay});
        b.start();
        b.run();
        CHECK_EQ(b.r(7), 0x12);
        CHECK_EQ(b.r(8), 0x3400);
        CHECK_EQ(b.r(9), 0x34);
        CHECK((b.psw() & psw::kV) != 0);
    });
}

TEST(an_interrupt_pushes_and_reti_goes_back) {
    on_every_engine([](Bench& b) {
        b.code(kFlashBase + 4 * kNode, {0x00EA, 0x0700});
        b.code(kHandler, {0x5108, 0x88FB});               // ADD R5, #1; RETI
        b.code(kMain, {0xB0E6, 0x0044,                    // MOV T2IC, #44h: enabled, level 1
                       0x88E6, 0x0800,                    // MOV PSW, #0800h: IEN
                       0xF1F6, kRaise,                    // MOV E000h, R1
                       0xF1F6, kRaise,                    // and again
                       0x6108,                            // ADD R6, #1
                       kStay});
        b.start();
        b.run();
        CHECK_EQ(b.r(5), 2);
        CHECK_EQ(b.r(6), 1);
        CHECK_EQ(b.m.interrupts_taken(), 2u);
        CHECK_EQ(b.m.cpu().sp, 0xFC00);
        CHECK_EQ(b.psw() >> 12, 0);
    });
}

TEST(the_pec_moves_data_and_interrupts_when_its_count_runs_out) {
    on_every_engine([](Bench& b) {
        b.code(kFlashBase + 4 * kNode, {0x00EA, 0x0700});
        b.code(kHandler, {0x5108, 0x88FB});
        b.code(kMain, {0xB0E6, 0x0078,  // MOV T2IC, #78h: enabled, level 14, group 0: channel 0
                       0x88E6, 0x0800, 0xF1F6, kRaise, 0xF1F6, kRaise, 0xF1F6, kRaise, kStay});
        b.start();
        b.m.write16(kData, 0xBEEF);
        b.m.write16(sfr::kPecc0, 0x0202);  // two words, the destination stepping up
        b.m.write16(0xEC40, uint16_t(kData));
        b.m.write16(0xEC42, 0xD000);
        Recorder recorder;
        b.m.record(&recorder);
        b.run();
        b.m.record(nullptr);
        const std::vector<sim::common::Profile::Move> moves{{kData, 0xD000, 2, 1}, {kData, 0xD002, 2, 1}};
        CHECK(recorder.profile().moves == moves);
        CHECK_EQ(b.m.pec_transfers(), 2u);
        CHECK_EQ(b.m.peek16(0xD000), 0xBEEF);
        CHECK_EQ(b.m.peek16(0xD002), 0xBEEF);
        CHECK_EQ(b.m.peek16(0xD004), 0);
        CHECK(b.r(5) >= 1);
    });
}

TEST(a_misaligned_word_and_no_instruction_trap) {
    on_every_engine([](Bench& b) {
        b.code(kFlashBase + 0x28, {0x00EA, 0x0700});
        b.code(kHandler, {0xF7F2, 0xFFAC, kStay});  // MOV R7, TFR
        b.code(kMain, {0xF1E6, 0xD001, 0x21A8, kStay});  // MOV R2, [R1]
        b.start();
        b.run();
        CHECK((b.r(7) & 0x0004) != 0);  // ILLOPA
    });
}

TEST(a_trap_flag_set_by_software_traps) {
    struct Case {
        uint16_t flag;
        uint32_t vector;
    };
    for (const Case c : {Case{0x8000, 0x08}, Case{0x4000, 0x10}, Case{0x2000, 0x18}, Case{0x1000, 0x20}, Case{0x0080, 0x28},
                         Case{0x0010, 0x28}, Case{0x0008, 0x28}, Case{0x0004, 0x28}, Case{0xC080, 0x08}}) {  // the first of several
        on_every_engine([&c](Bench& b) {
            for (const uint32_t vector : {0x08u, 0x10u, 0x18u, 0x20u, 0x28u}) {
                b.code(kFlashBase + vector, {0xF7E6, uint16_t(vector), 0x00EA, 0x0700});  // MOV R7, #vector
            }
            // the handler: MOV R6, TFR; MOV TFR, ZEROS; ADD R5, #1; RETI
            b.code(kHandler, {0xF6F2, 0xFFAC, 0x8EF6, 0xFFAC, 0x5108, 0x88FB});
            b.code(kMain, {0xF1E6, c.flag, 0xF1F6, 0xFFAC, 0x34E0, kStay});  // MOV R1, #flag; MOV TFR, R1; MOV R4, #3
            b.start();
            b.run();
            CHECK_EQ(b.r(7), c.vector);
            CHECK_EQ(b.r(6), c.flag);
            CHECK_EQ(b.r(5), 1);  // once: clearing it is no trap
            CHECK_EQ(b.r(4), 3);  // and it went on
        });
    }
}

TEST(code_where_there_is_none_stops_the_run) {
    on_every_engine([](Bench& b) {
        b.code(kMain, {0x30FA, 0x0000});  // JMPS 30'0000h
        b.start();
        const Stop stop = b.run();
        CHECK(stop.kind == StopKind::Illegal);
        CHECK_EQ(stop.pc, 0x30'0000u);
    });
}

TEST(cut_runs_equal_one_run_and_a_snapshot_continues) {
    on_every_engine([](Bench& b) {
        const std::initializer_list<uint16_t> program = {0x1108, 0x21F0 & 0xFFFF, 0xF1F6, 0xD000, 0x4100, 0xFA0D};
        b.code(kMain, program);
        b.start();
        Bench cut(b.m.cfg.engine);
        cut.code(kMain, program);
        cut.start();
        b.run(3000);
        for (int k = 0; k < 3000; k++) {
            cut.m.run_until(uint64_t(k) + 1);
        }
        cut.m.run_until(b.m.now());
        CHECK(b.m.cpu() == cut.m.cpu());
        const auto snapshot = b.m.snapshot();
        b.run(1000);
        const CpuState after = b.m.cpu();
        b.m.restore(snapshot);
        b.m.run_until(after.cycles);
        CHECK(b.m.cpu() == after);
    });
}

TEST(a_pc_watch_and_a_data_watch_stop) {
    on_every_engine([](Bench& b) {
        b.code(kMain, {0x1108, 0xF1F6, 0xD000, 0xFC0D});  // ADD R1, #1; MOV D000h, R1; JMPR main
        b.start();
        b.run(500);
        b.m.watch_pc(kMain + 2, true);
        Stop stop = b.run(500);
        CHECK(stop.kind == StopKind::Watch);
        CHECK_EQ(stop.pc, kMain + 2);
        b.m.watch_pc(kMain + 2, false);
        const uint16_t next = b.r(1);
        b.m.add_data_watch({.begin = 0xD000, .end = 0xD002, .on_read = false, .on_write = true,
                            .fn = [](uint32_t, uint8_t, bool) { return true; }});
        stop = b.run(500);
        CHECK(stop.kind == StopKind::Break);
        CHECK_EQ(b.m.peek16(0xD000), next);
    });
}

TEST(images_that_do_not_fit) {
    Bench b(Engine::Interpreter);
    const std::vector<uint8_t> image(0x100);
    for (const uint32_t address : {0u, 0xBF'FFFFu, kFlashBase + kFlashSize - 0x80, 0xFFFF'FFF0u}) {
        bool refused = false;
        try {
            b.m.load_flash(address, image);
        } catch (const std::invalid_argument&) {
            refused = true;
        }
        CHECK(refused);
    }
}

// ---------------------------------------------------------------------------------- found by tools/engine_diff

// A trace made while the call was not taken went to the subroutine without the return address on the stack.
TEST(a_conditional_call_first_not_taken_then_taken) {
    for (const Engine engine : kEngines) {
        Bench b(engine, 8);
        b.code(kSub, {0x5108, 0x00CB});  // ADD R5, #1; RET
        b.code(kMain, {0x1108,           // main: ADD R1, #1
                       0xF146, 0x0100,   // CMP R1, #100h
                       0x20CA, 0x0600,   // CALLA cc_Z, sub
                       0x6108,           // ADD R6, #1
                       0xF90D});         // JMPR main
        b.start();
        b.run(8000);
        CHECK(b.r(1) > 0x100);
        CHECK_EQ(b.r(5), 1);
        CHECK_EQ(b.m.cpu().sp, 0xFC00);
    }
}

// The byte at an odd flash address came out as the even one's.
TEST(a_byte_at_an_odd_flash_address) {
    on_every_engine([](Bench& b) {
        b.code(0xC0'0800, {0xAB12});
        b.code(kMain, {0x00E6, 0x0300,   // MOV DPP0, #300h
                       0x00CC, 0x00CC, 0x00CC,
                       0xF2F3, 0x0800,   // MOVB RL1, 0800h
                       0xF4F3, 0x0801,   // MOVB RL2, 0801h
                       0xFB0D});         // JMPR to the first MOVB
        b.start();
        b.run(3000);
        CHECK_EQ(b.r(1), 0x12);
        CHECK_EQ(b.r(2), 0xAB);
    });
}

// ---------------------------------------------------------------------------------- what the JIT does its own way

// Both ways out of a branch that toggles its bit, one of them always the side a trace does not follow.
TEST(jbc_and_jnbs_taken_every_other_time) {
    CpuState expected;
    for (const Engine engine : kEngines) {
        Bench b(engine, 8);
        b.code(kMain, {0x1108,                  // main: ADD R1, #1
                       0xF5AA, 0x7002,          // JBC R5.7, skip
                       0xF57F, 0x6108,          // BSET R5.7; ADD R6, #1
                       0xF5BA, 0x9002,          // skip: JNBS R5.9, main1
                       0xF59E, 0x7108,          // BCLR R5.9; ADD R7, #1
                       0xF60D});                // main1: JMPR main
        b.start();
        b.run(6000);
        if (engine == Engine::Interpreter) {
            expected = b.m.cpu();
            CHECK(b.r(1) > 100);
            CHECK(b.r(6) >= b.r(1) / 2 && b.r(6) <= b.r(1) / 2 + 1);
            CHECK(b.r(7) >= b.r(1) / 2 - 1 && b.r(7) <= b.r(1) / 2 + 1);
        }
        CHECK(b.m.cpu() == expected);
    }
}

TEST(shifts_by_a_register_with_every_count) {
    CpuState expected;
    for (const Engine engine : kEngines) {
        Bench b(engine, 8);
        b.code(kMain, {0xF8E6, 0x9234,          // MOV R8, #9234h
                       0x4108,                  // loop: ADD R4, #1
                       0x18F0, 0x144C,          // MOV R1, R8; SHL R1, R4
                       0xF6F2, 0xFF10,          // MOV R6, PSW
                       0x3100, 0x3600, 0x331C,  // ADD R3, R1; ADD R3, R6; ROL R3, #3 (or errors cancel out)
                       0x18F0, 0x146C,          // MOV R1, R8; SHR R1, R4
                       0xF6F2, 0xFF10, 0x3100, 0x3600, 0x331C,
                       0x18F0, 0x14AC,          // MOV R1, R8; ASHR R1, R4
                       0xF6F2, 0xFF10, 0x3100, 0x3600, 0x331C,
                       0xE90D});                // JMPR loop
        b.start();
        b.run(6000);
        if (engine == Engine::Interpreter) {
            expected = b.m.cpu();
            CHECK(b.r(4) > 64);  // the count is its low four bits
        }
        CHECK(b.m.cpu() == expected);
    }
}
