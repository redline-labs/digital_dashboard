// The CPU12's half of a debugger target.
#include <unistd.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "hcs12/target.h"
#include "mctest/test.h"
#include "target_contract.h"

using namespace sim::hcs12;
using sim::common::TargetStopKind;

namespace {

// Register 2 is COUNT. Reading it as the CPU does clears it.
class Counter final : public Periph {
   public:
    Counter() : Periph("counter") {
    }
    uint8_t count = 7;
    std::span<const DeviceRegister> registers() const override {
        static constexpr std::array<DeviceRegister, 1> kRegisters{{{"COUNT", 2}}};
        return kRegisters;
    }
    uint8_t peek(uint16_t offset) override {
        return offset == 2 ? count : 0;
    }
    uint8_t read(uint16_t) override {
        return std::exchange(count, uint8_t{0});
    }
    void write(uint16_t, uint8_t) override {
    }
};

class Bare final : public Target {
   public:
    explicit Bare(Machine& m) : Target(m, {}, {.stack_top = 0x4000, .code_start = 0xC000},
                                      {.board = "bare", .firmware = "f1"}) {
    }
    void reset() override {
        m_.reset(ResetCause::PowerOn);
    }
};

struct Bench {
    Machine m;
    Bare t{m};

    explicit Bench(CpuEngine engine = CpuEngine::Block) : m(MachineConfig{.engine = engine}) {
        m.mem.add_ram(0x3800, 0x800);
        m.mem.add_flash(0xC000, 0x4000);
        auto counter = std::make_shared<Counter>();
        m.add(counter);
        m.mem.add_device(0x0010, 4, *counter);
        // ldaa #5; jsr $C010; bra *; C010: staa $FFFF; rts
        put(0xC000, {0x86, 0x05, 0x16, 0xC0, 0x10, 0x20, 0xFE});
        put(0xC010, {0x7A, 0xFF, 0xFF, 0x3D});
        m.cpu.pc = 0xC000;
        m.cpu.sp = 0x4000;
    }
    void put(uint16_t at, const std::vector<uint8_t>& bytes) {
        m.set_flash(at, bytes);
    }
};

constexpr CpuEngine kEngines[] = {CpuEngine::Interpreter, CpuEngine::Block, CpuEngine::Jit};

}  // namespace

TEST(what_the_debugger_relies_on) {
    Bench b;
    sim::common::test::check_target(b.t);
}

TEST(registers_by_name) {
    Bench b;
    CHECK(b.t.write_register("d", 0x1234) && b.t.read_register("a") == 0x12u && b.t.read_register("b") == 0x34u);
    CHECK(b.t.write_register("a", 0xAB) && b.t.write_register("b", 0xCD) && b.t.read_register("d") == 0xABCDu);
    CHECK(b.t.write_register("ccr", 0x55) && b.t.read_register("ccr") == 0x55u);
    CHECK(b.t.write_register("pc", 0x1'C010) && b.t.pc() == 0xC010);
}

TEST(a_call_and_the_way_back) {
    Bench b;
    b.t.step_instruction(1000);
    CHECK(b.t.decode(0xC002).call && b.t.decode(0xC013).ret);
    b.t.step_instruction(1000);
    CHECK_EQ(b.t.pc(), 0xC010u);
    CHECK(b.t.return_addresses() == std::vector<uint64_t>({0xC005}));
    b.t.write_register("sp", 0x4000);
    CHECK(b.t.return_addresses().empty());
}

TEST(a_device_register_reads_without_side_effects) {
    Bench b;
    std::string error;
    CHECK(b.t.read_device_name("counter.COUNT", error) == 7.0 && b.t.read_device_name("counter.COUNT", error) == 7.0);
    CHECK(!b.t.read_device_name("counter.NONE", error));
    CHECK_EQ(error, "counter.NONE: counter has no register NONE");
}

TEST(a_watch_on_the_last_byte_there_is) {
    for (const CpuEngine engine : kEngines) {
        Bench b(engine);
        uint64_t at = 0;
        b.t.add_data_watch(0xFFFF, 0x1'0000, false, true, [&at](uint64_t address, uint8_t, bool) {
            at = address;
            return true;
        });
        const auto stop = b.t.run_until(1000);
        CHECK(stop.kind == TargetStopKind::DataWatch);
        CHECK_EQ(at, 0xFFFFu);
        CHECK_EQ(stop.pc, 0xC013u);
    }
}

TEST(a_profile_says_what_it_is_of) {
    Bench b;
    std::string error;
    CHECK(!b.t.write_profile("/nowhere/at/all", error) && error == "nothing was recorded");
    CHECK(b.t.set_profiling(true));
    b.t.run_until(b.t.now() + 100);
    CHECK_EQ(b.t.profile_status()["recording"], true);
    CHECK_EQ(b.t.profile_status()["instructions"], 5);
    CHECK(!b.t.write_profile("/nowhere/at/all", error) && error == "cannot write /nowhere/at/all");
    CHECK(b.t.set_profiling(false));
    CHECK(b.m.recorder() == nullptr);

    const auto path = std::filesystem::temp_directory_path() / ("hcs12_test_target_" + std::to_string(::getpid()));
    CHECK(b.t.write_profile(path.string(), error));
    std::stringstream text;
    text << std::ifstream(path).rdbuf();
    std::filesystem::remove(path);
    const auto profile = sim::common::profile_from_text(text.str());
    CHECK_EQ(profile.board, "bare");
    CHECK_EQ(profile.firmware, "f1");
    CHECK_EQ(profile.instructions.size(), 5u);
    b.t.clear_profile();
    CHECK_EQ(b.t.profile_status()["instructions"], 0);
}

TEST(a_recorder_goes_with_its_target) {
    Machine m;
    {
        Bare t(m);
        t.set_profiling(true);
        CHECK(m.recorder() != nullptr);
    }
    CHECK(m.recorder() == nullptr);
}

TEST(one_firmware_is_not_another) {
    const std::array<uint8_t, 3> code{1, 2, 3};
    const std::array<uint8_t, 3> other{1, 2, 4};
    CHECK_EQ(firmware_hash(code).size(), 64u);
    CHECK(firmware_hash(code) != firmware_hash(other));
}
