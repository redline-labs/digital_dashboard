// The e200's half of a debugger target.
#include <vector>

#include "e200/assembler.h"
#include "e200/target.h"
#include "mctest/test.h"
#include "target_contract.h"

using namespace sim::e200;
using sim::common::TargetStopKind;

namespace {

constexpr uint32_t kRom = 0, kTop = 0xFFF0'0000;  // the last megabyte

class Bare final : public Target {
   public:
    explicit Bare(Machine& m) : Target(m, {}) {
    }
    void reset() override {
        m_.reset();
    }
};

struct Bench {
    Machine m;
    Bare t{m};

    explicit Bench(Engine engine = Engine::Block) : m(MachineConfig{.engine = engine}) {
        m.map_rom(kRom, 0x100000);
        m.map_ram(kTop, 0x100000);
        m.state.tlb1[1] = TlbEntry{0x80000500, kRom, kRom | 0x3F};
        m.state.tlb1[2] = TlbEntry{0x80000500, kTop, kTop | 0x3F};
        m.state.pc = kRom;
        m.translation_changed();
        // li r3, -1; bl +12; b .; nop; stb r3, 0(r3), which is the last byte there is; blr
        Asm a(kRom);
        a.li(3, -1);
        a.word(0x4800'000D);
        a.word(0x4800'0000);
        a.nop();
        a.stb(3, 0, 3);
        a.word(0x4E80'0020);
        const auto bytes = a.bytes();
        CHECK(m.load_image(kRom, bytes.data(), bytes.size()));
    }
};

constexpr Engine kEngines[] = {Engine::Interpreter, Engine::Block, Engine::Jit};

}  // namespace

TEST(what_the_debugger_relies_on) {
    Bench b;
    sim::common::test::check_target(b.t);
}

TEST(registers_by_name) {
    Bench b;
    CHECK(b.t.write_register("sp", 0xFFFF'0000) && b.t.read_register("r1") == 0xFFFF'0000u);
    CHECK(!b.t.registers().contains("sp"));
    CHECK(b.t.write_register("pc", 0x13) && b.t.pc() == 0x10);
    CHECK(b.t.write_register("ctr", 0x1'2345'6789ull) && b.t.read_register("ctr") == 0x2345'6789u);
    CHECK(!b.t.write_register("tb", 1) && !b.t.write_register("dec", 1));
    // memory is what the MMU translates: without the entry nothing is there
    uint8_t byte = 0;
    CHECK(b.t.peek(0, &byte, 1));
    b.m.state.tlb1[1] = TlbEntry{};
    CHECK(!b.t.peek(0, &byte, 1) && !b.t.decode(0).valid);
}

TEST(another_process_does_not_have_the_last_ones_pages) {
    Bench b;
    b.m.state.tlb1[0] = TlbEntry{};                               // the boot page a reset leaves, anyone's
    b.m.state.tlb1[2] = TlbEntry{0x80010500, kTop, kTop | 0x3F};  // process 1's
    CHECK(b.t.write_register("pid0", 1));
    for (int k = 0; k < 3; k++) {
        b.t.step_instruction(100);
    }
    CHECK_EQ(b.t.pc(), 0x14u);  // past the store, whose page the fast path now has
    b.t.write_register("pc", 0x10);
    b.t.write_register("pid0", 2);
    b.t.step_instruction(100);
    CHECK(b.t.pc() != 0x14);
}

TEST(a_call_and_the_way_back) {
    Bench b;
    b.t.step_instruction(100);
    CHECK(b.t.decode(4).call && !b.t.decode(8).call && b.t.decode(0x14).ret);
    b.t.step_instruction(100);
    CHECK_EQ(b.t.pc(), 0x10u);
    CHECK(b.t.return_addresses() == std::vector<uint64_t>({8}));
    // LR saved in the caller's frame, and one more frame whose word follows no call
    const auto word = [&b](uint32_t at, uint32_t value) {
        const uint8_t bytes[4] = {uint8_t(value >> 24), uint8_t(value >> 16), uint8_t(value >> 8), uint8_t(value)};
        CHECK(b.t.poke(at, bytes, 4));
    };
    word(kTop + 0x100, kTop + 0x200);
    word(kTop + 0x204, 8);
    word(kTop + 0x200, kTop + 0x300);
    word(kTop + 0x304, 0x10);
    word(kTop + 0x300, kTop + 0x100);  // down again: the chain ends
    b.t.write_register("lr", 0);
    b.t.write_register("sp", kTop + 0x100);
    CHECK(b.t.return_addresses() == std::vector<uint64_t>({8}));
}

// The watch's end is past what 32 bits hold: it was cut to the last address, and that byte never fired.
TEST(a_watch_on_the_last_byte_there_is) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        uint64_t at = 0;
        b.t.add_data_watch(0xFFFF'FFFF, 0x1'0000'0000, false, true, [&at](uint64_t address, uint8_t, bool) {
            at = address;
            return true;
        });
        const auto stop = b.t.run_until(100);
        CHECK(stop.kind == TargetStopKind::DataWatch);
        CHECK_EQ(at, 0xFFFF'FFFFu);
        CHECK_EQ(stop.pc, 0x14u);
        // and again: the page of a watch stays out of the engines' fast path
        at = 0;
        b.t.write_register("pc", 0x10);
        CHECK(b.t.run_until(b.t.now() + 100).kind == TargetStopKind::DataWatch);
        CHECK_EQ(at, 0xFFFF'FFFFu);
    }
}
