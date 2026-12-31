// The run loop's contract, on every engine: limits, interrupts and their delay after CLI, WAI, and code that changes.
#include <memory>
#include <vector>

#include "flat_env.h"
#include "hcs12/engines.h"
#include "hcs12/jit/jit_engine.h"
#include "mctest/test.h"

using namespace sim::hcs12;
using namespace sim::hcs12::test;

namespace {

constexpr uint16_t kCode = 0x9000;
// Enough for a program that ends in `bra *`. (The JIT enters a block only if all of it fits: with just the cycles of what
// a test looks at, it would be the interpreter's.)
constexpr uint64_t kPlenty = 100;

struct Bench {
    FlatEnv env;
    CpuState s;
    DecodeCache decoded;
    jit::JitCache jit{decoded, size_t{1} << 20};

    explicit Bench(std::initializer_list<uint8_t> code) {
        decoded.on_clear = [this] { jit.drop(); };
        env.cpu = &s;
        env.load(kCode, code);
        env.word(0xFFF2, 0xA000);
        env.load(0xA000, {0x0B});  // rti
        s.pc = kCode;
        s.sp = 0x2000;
        s.ccr = 0;
    }
    Stop run(CpuEngine engine, uint64_t cycles) {
        env.limit = s.cycles + cycles;
        switch (engine) {
            case CpuEngine::Interpreter: return interpret(s, env);
            case CpuEngine::Block: return run_blocks(s, env, decoded);
            case CpuEngine::Jit: return jit::host_supported() ? jit::run_jit(s, env, decoded, jit) : run_blocks(s, env, decoded);
        }
        return {};
    }
};

template <class F>
void on_each_engine(F&& f) {
    for (const CpuEngine e : {CpuEngine::Interpreter, CpuEngine::Block, CpuEngine::Jit}) {
        f(e);
    }
}

}  // namespace

TEST(a_run_ends_with_the_instruction_that_reaches_the_limit) {
    on_each_engine([](CpuEngine e) {
        for (uint64_t limit = 1; limit < 40; limit++) {
            Bench b({0x08, 0x08, 0x20, 0xFC});  // inx; inx; bra -4: 5 cycles
            CHECK(b.run(e, limit).kind == StopKind::Limit);
            const uint64_t rest = limit % 5;
            CHECK_EQ(b.s.cycles, rest >= 3 ? limit - rest + 5 : limit);
            CHECK_EQ(b.s.x, uint16_t(limit / 5 * 2 + (rest >= 2 ? 2 : rest)));
        }
    });
}

// CLI holds interrupts off for the instruction after it: CLI, WAI cannot miss the one it waits for.
TEST(an_interrupt_comes_an_instruction_after_cli) {
    on_each_engine([](CpuEngine e) {
        Bench b({0x10, 0xEF, 0x08, 0x08, 0x20, 0xFE});  // cli; inx; inx; bra *
        b.s.ccr = ccr::kI;
        b.env.irq = 0xFFF2;
        b.run(e, 3);
        CHECK(b.s.pc == 0xA000 && b.s.x == 1 && b.env.word(0x1FFE) == kCode + 3 && b.s.flag(ccr::kI));
        CHECK_EQ(b.s.cycles, 11u);
    });
}

TEST(an_interrupt_that_a_store_raises) {
    on_each_engine([](CpuEngine e) {
        Bench b({0x7A, 0x04, 0x00, 0x08, 0x20, 0xFE});  // staa $0400; inx
        b.s.set_a(1);
        b.run(e, 4);
        CHECK(b.s.x == 0 && b.env.word(0x1FFE) == kCode + 3);
    });
}

TEST(wai_has_stacked_already) {
    on_each_engine([](CpuEngine e) {
        Bench b({0x3E, 0x08, 0x20, 0xFE});
        CHECK(b.run(e, 100).kind == StopKind::Sleep);
        CHECK(b.s.stacked && b.s.sp == 0x1FF7 && b.s.cycles == 8);
        b.env.irq = 0xFFF2;
        b.run(e, 1);
        CHECK(b.s.pc == 0xA000 && b.s.sp == 0x1FF7 && b.s.cycles == 13);
        b.env.irq = 0;
        b.run(e, 9);
        CHECK(b.s.x == 1 && b.s.sp == 0x2000);
    });
}

TEST(stop_only_when_it_is_enabled) {
    on_each_engine([](CpuEngine e) {
        Bench b({0x18, 0x3E, 0x20, 0xFE});
        b.s.ccr = ccr::kS;
        CHECK(b.run(e, 5).kind == StopKind::Limit && b.s.sp == 0x2000);
        Bench enabled({0x18, 0x3E, 0x20, 0xFE});
        CHECK(enabled.run(e, 5).kind == StopKind::StopMode && enabled.s.stacked && enabled.s.cycles == 9);
    });
}

// A device that wants the run to end, in the middle of what would be a block.
TEST(a_limit_that_moves) {
    on_each_engine([](CpuEngine e) {
        Bench b({0x7A, 0x04, 0x01, 0x08, 0x08, 0x08, 0x20, 0xFE});  // staa $0401; inx...
        b.s.set_a(1);  // one cycle after the store's end
        b.run(e, 1000);
        CHECK_EQ(b.s.cycles, 4u);
        CHECK_EQ(b.s.x, 1);
    });
}

TEST(code_in_ram_may_change_under_the_cpu) {
    on_each_engine([](CpuEngine e) {
        Bench b({0x06, 0x10, 0x00});                                              // jmp $1000
        b.env.load(0x1000, {0x72, 0x10, 0x04, 0x86, 0x10, 0x04, 0x31, 0xF8, 0x20, 0xFE});  // inc $1004; ldaa #$10; dbne b,$1000
        b.s.set_b(3);
        b.run(e, 3 + 3 * 8);
        CHECK_EQ(int(b.s.a()), 0x13);
    });
}

TEST(code_in_flash_that_was_replaced) {
    on_each_engine([](CpuEngine e) {
        Bench b({0x86, 0x11, 0x20, 0xFC});  // ldaa #$11; bra -4
        b.run(e, 50);
        CHECK_EQ(int(b.s.a()), 0x11);
        CHECK(e == CpuEngine::Interpreter || b.decoded.uses(kCode + 1, 1));
        b.env.load(kCode + 1, {0x22});
        b.decoded.clear();
        b.run(e, 50);
        CHECK_EQ(int(b.s.a()), 0x22);
    });
}

// A word whose second byte is not where the first is.
TEST(a_word_across_a_border) {
    on_each_engine([](CpuEngine e) {
        Bench b({0xFC, 0x03, 0xFF, 0x7C, 0x7F, 0xFF, 0xEE, 0x00, 0x20, 0xFE});  // ldd $03FF; std $7FFF; ldx 0,x
        b.env.load(0x03FF, {0x12, 0x34});
        b.s.x = 0xFFFF;
        b.env.load(0xFFFF, {0xAB});
        b.env.load(0x0000, {0xCD});
        b.run(e, kPlenty);
        CHECK(b.s.d == 0x1234 && b.env.accesses.size() == 1 && b.env.accesses[0].address == 0x0400);
        CHECK(b.env.flat->bytes[0x7FFF] == 0x12 && b.env.flat->bytes[0x8000] == 0x00);
        CHECK_EQ(b.s.x, 0xABCD);
    });
}

// $FFFF is flash and $0000 is RAM: the instruction there is half of each.
TEST(an_instruction_that_runs_from_flash_into_ram) {
    on_each_engine([](CpuEngine e) {
        Bench b({});
        b.env.load(0xFFFF, {0x86});                    // ldaa #
        b.env.load(0x0000, {0x11, 0x72, 0x00, 0x00, 0x06, 0xFF, 0xFF});  // $11; inc $0000; jmp $FFFF
        b.s.pc = 0xFFFF;
        b.run(e, 3 * 8);
        CHECK_EQ(int(b.s.a()), 0x13);
    });
}

TEST(a_word_at_the_last_address_there_is) {
    on_each_engine([](CpuEngine e) {
        Bench b({0xCC, 0x7F, 0x01, 0xC3, 0x00, 0xFF, 0xFC, 0xFF, 0xFF, 0x20, 0xFE});  // ldd, addd (leaves C and V); ldd $FFFF
        b.env.load(0xFFFF, {0xAB});
        b.env.load(0x0000, {0xCD});
        b.run(e, kPlenty);
        CHECK_EQ(b.s.d, 0xABCD);
    });
}

// The JIT looks at what a block reaches from X, Y and SP once, at its start.
TEST(a_register_that_went_below_0_and_an_offset_that_comes_back) {
    on_each_engine([](CpuEngine e) {
        Bench b({0x1A, 0x10, 0xA6, 0xE0, 0x18, 0x20, 0xFE});  // leax -16,x; ldaa 24,x
        b.s.x = 8;
        b.env.load(0x0010, {0x5A});
        b.run(e, kPlenty);
        CHECK_EQ(b.s.x, 0xFFF8);
        CHECK_EQ(int(b.s.a()), 0x5A);
    });
}

TEST(registers_of_a_device_behind_x) {
    on_each_engine([](CpuEngine e) {
        Bench b({0xA6, 0x01, 0x68, 0x00, 0xE6, 0x1F, 0x20, 0xFE});  // ldaa 1,x; asl 0,x; ldab -1,x
        b.s.x = 0x0402;
        b.env.load(0x0401, {0x33, 0xC1, 0x7F});
        b.run(e, kPlenty);
        CHECK(b.s.a() == 0x7F && b.s.b() == 0x33);
        CHECK_EQ(b.env.accesses.size(), 4u);
        CHECK(b.env.accesses.size() == 4 && b.env.accesses[2].write && b.env.accesses[2].address == 0x0402 && b.env.accesses[2].value == 0x82);
        CHECK(b.s.flag(ccr::kC) && !b.s.flag(ccr::kV) && !b.s.flag(ccr::kN));  // V and N are ldab's, C is asl's
    });
}

TEST(rti_with_an_interrupt_waiting) {
    on_each_engine([](CpuEngine e) {
        for (const uint8_t ccr_there : {uint8_t{0x05}, uint8_t(0x05 | ccr::kI), uint8_t(0x05 | ccr::kX)}) {
            Bench b({0x0B});
            b.s.ccr = ccr::kI;
            b.s.sp = 0x1F00;
            b.env.load(0x1F00, {ccr_there, 0x22, 0x11, 0x33, 0x44, 0x55, 0x66, 0x91, 0x00});
            b.env.load(0x9100, {0x08, 0x20, 0xFE});  // inx
            b.s.pc = 0x9100;  // (once, so that the JIT has somewhere to go on)
            b.run(e, kPlenty);
            b.s.pc = kCode;
            b.env.irq = 0xFFF2;
            b.run(e, 8 + 4);  // inx and bra would fit
            if ((ccr_there & ccr::kI) != 0) {
                CHECK(b.s.x == 0x3345 && b.s.sp == 0x1F09 && b.s.d == 0x1122 && b.s.y == 0x5566);
            } else {  // before the next instruction. (X cannot be set by it)
                CHECK(b.s.pc == 0xA000 && b.s.x == 0x3344 && b.s.sp == 0x1F00 && b.env.word(0x1F07) == 0x9100);
                CHECK_EQ(int(b.env.flat->bytes[0x1F00]), 0x05);
            }
        }
    });
}

// The JIT leaves out flags that the block overwrites, but not where the block may be left.
TEST(the_flags_an_interrupt_inside_a_block_stacks) {
    on_each_engine([](CpuEngine e) {
        Bench b({0x14, 0x01, 0x86, 0x80, 0x7A, 0x04, 0x00, 0x87, 0x20, 0xFE});  // sec; ldaa #$80; staa $0400; clra
        b.run(e, kPlenty);
        CHECK_EQ(int(b.env.flat->bytes[0x1FF7]), ccr::kN | ccr::kC);
    });
}

TEST(the_flags_at_a_limit_inside_a_block) {
    on_each_engine([](CpuEngine e) {
        Bench b({0x86, 0x80, 0x87, 0x20, 0xFE});  // ldaa #$80; clra
        b.run(e, 1);
        CHECK(b.s.pc == kCode + 2 && b.s.ccr == ccr::kN);
        b.run(e, 1);
        CHECK(b.s.pc == kCode + 3 && b.s.ccr == ccr::kZ);
    });
}
