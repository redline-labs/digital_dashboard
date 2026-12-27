// The ARMv7's half of a debugger target: one CPU of several.
#include <vector>

#include "armv7/target.h"
#include "mctest/test.h"
#include "target_contract.h"

using namespace sim::armv7;
using sim::common::TargetStopKind;

namespace {

constexpr uint32_t kTop = 0xFFFF'F000;
constexpr uint32_t kCode0 = 0x1000, kCode1 = 0x3000;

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

    explicit Bench(Engine engine = Engine::Block) : m(MachineConfig{.cores = 2, .engine = engine}) {
        m.map_ram(0, 0x100000);
        m.map_ram(kTop, 0x1000);
        // mov r0, #5; bl 1010; b .; -; 1010: bx lr
        put(kCode0, {0xE3A0'0005, 0xEB00'0001, 0xEAFF'FFFE, 0, 0xE12F'FF1E});
        // mvn r1, #0; strb r1, [r1], which is the last byte there is; b .
        put(kCode1, {0xE3E0'1000, 0xE5C1'1000, 0xEAFF'FFFE});
        m.core(0).state.pc = kCode0;
        m.core(1).state.pc = kCode1;
    }
    void put(uint32_t at, const std::vector<uint32_t>& words) {
        for (const uint32_t w : words) {
            const uint8_t bytes[4] = {uint8_t(w), uint8_t(w >> 8), uint8_t(w >> 16), uint8_t(w >> 24)};
            CHECK(m.load_image(at, bytes, 4));
            at += 4;
        }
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
    CHECK(b.t.write_register("sp", 0x8000) && b.t.read_register("r13") == 0x8000u);
    CHECK(b.t.write_register("r15", kCode0 + 7) && b.t.pc() == kCode0 + 4);  // the pc, to a word in ARM state
    CHECK(!b.t.write_register("cpsr", 0) && !b.t.write_register("core", 1) && !b.t.write_register("thumb", 1));
    CHECK_EQ(b.t.registers()["thumb"], false);
    // SPSR is of a mode an exception enters
    CpuState& s = b.m.core(0).state;
    s.cpsr = (s.cpsr & ~0x1Fu) | 0x1F;  // System
    CHECK(!b.t.registers().contains("spsr") && !b.t.read_register("spsr"));
    s.cpsr = (s.cpsr & ~0x1Fu) | 0x13;  // Supervisor
    CHECK(b.t.registers().contains("spsr") && b.t.read_register("spsr"));
    // two of the extension's are in one
    CHECK(b.t.write_register("d15", 0x1122334455667788) && b.t.write_register("s31", 0xFFFFFFFF99AABBCC));
    CHECK(b.t.read_register("d15") == 0x99AABBCC55667788 && b.t.read_register("s30") == 0x55667788u);
    CHECK(b.t.read_register("s31") == 0x99AABBCCu && !b.t.registers().contains("d0"));
}

TEST(a_core_is_selected) {
    Bench b;
    std::string error;
    CHECK(b.t.read_device_name("core", error) == 0.0 && b.t.read_device_name("waiting", error) == 0.0);
    for (const nlohmann::json& bad : {nlohmann::json(2), nlohmann::json(-1), nlohmann::json("1"), nlohmann::json(0.5)}) {
        CHECK(b.t.write_device_name("core", bad) == "core: 0 or 1");
    }
    CHECK_EQ(b.t.selected(), 0u);
    CHECK(b.t.write_device_name("core", 1u) == "");
    CHECK_EQ(b.t.pc(), kCode1);
    CHECK(b.t.read_register("core") == 1u);
    // a step moves that core alone
    b.t.step_instruction(100);
    CHECK_EQ(b.t.pc(), kCode1 + 4);
    CHECK_EQ(b.m.core(0).state.pc, kCode0);
    // a snapshot has the selection
    const auto snapshot = b.t.snapshot();
    b.t.write_device_name("core", 0u);
    b.t.restore(snapshot);
    CHECK_EQ(b.t.selected(), 1u);
}

TEST(a_stop_selects_the_core_that_stopped) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.t.watch_pc(kCode1 + 4, true);
        CHECK(b.t.run_until(5000).kind == TargetStopKind::PcWatch);
        CHECK_EQ(b.t.selected(), 1u);
        b.t.skip_pc_once(kCode1 + 4);
        // and the last byte there is can be watched
        uint64_t at = 0;
        b.t.add_data_watch(0xFFFF'FFFF, 0x1'0000'0000, false, true, [&at](uint64_t address, uint8_t, bool) {
            at = address;
            return true;
        });
        b.t.write_device_name("core", 0u);
        CHECK(b.t.run_until(5000).kind == TargetStopKind::DataWatch);
        CHECK_EQ(at, 0xFFFF'FFFFu);
        CHECK_EQ(b.t.selected(), 1u);
        // and again: the page of a watch stays out of the engines' fast path
        at = 0;
        b.t.watch_pc(kCode1 + 4, false);
        b.t.write_register("pc", kCode1 + 4);
        CHECK(b.t.run_until(b.t.now() + 5000).kind == TargetStopKind::DataWatch);
        CHECK_EQ(at, 0xFFFF'FFFFu);
    }
}

TEST(a_call_and_the_way_back) {
    Bench b;
    b.t.step_instruction(100);
    CHECK(b.t.decode(kCode0 + 4).call && b.t.decode(kCode0 + 0x10).ret);
    b.t.step_instruction(100);
    CHECK_EQ(b.t.pc(), kCode0 + 0x10);
    CHECK(b.t.return_addresses() == std::vector<uint64_t>({kCode0 + 8}));
    // the frame-pointer chain: {fp, lr} with fp at the saved lr; a chain that goes down ends
    b.put(0x4FFC, {0x5100, kCode0 + 8});
    b.put(0x50FC, {0x5000, kCode0 + 0x24});
    b.put(kCode0 + 0x20, {0xEB00'0000});
    b.t.write_register("lr", 0);
    b.t.write_register("r11", 0x5000);
    CHECK(b.t.return_addresses() == std::vector<uint64_t>({kCode0 + 8, kCode0 + 0x24}));
    b.t.write_register("r11", 0x9000'0000);  // nothing there
    CHECK(b.t.return_addresses().empty());
    CHECK(!b.t.decode(0x9000'0000).valid);
}

TEST(a_profile_goes_with_the_target) {
    Machine m(MachineConfig{});
    {
        Bare t(m);
        CHECK(t.set_profiling(true) && m.profile() != nullptr);
        std::string error;
        CHECK(!t.write_profile("/nowhere/at/all", error) && error == "cannot write /nowhere/at/all");
    }
    CHECK(m.profile() == nullptr);
}
