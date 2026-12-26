// The CPU08's half of a debugger target.
#include <array>
#include <memory>
#include <vector>

#include "hc08/target.h"
#include "mctest/test.h"
#include "target_contract.h"

using namespace sim::hc08;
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

   protected:
    uint8_t rd(uint16_t) override {
        return std::exchange(count, uint8_t{0});
    }
    void wr(uint16_t, uint8_t) override {
    }
};

class Bare final : public Target {
   public:
    explicit Bare(Machine& m) : Target(m, {}, {.stack_top = 0x00FF, .code_start = 0x8000}) {
    }
    void reset() override {
        m_.reset(ResetCause::PowerOn);
    }
};

struct Bench {
    Machine m;
    Bare t{m};

    explicit Bench(CpuEngine engine = CpuEngine::Block) : m(MachineConfig{.engine = engine}) {
        m.mem.add_ram(0x0040, 0x400);
        m.mem.add_flash(0x8000, 0x8000);
        auto counter = std::make_shared<Counter>();
        m.add(counter);
        m.map(0x0010, 4, *counter);
        // lda #5; jsr $8010; bra *; 8010: sta $FFFF; rts
        put(0x8000, {0xA6, 0x05, 0xCD, 0x80, 0x10, 0x20, 0xFE});
        put(0x8010, {0xC7, 0xFF, 0xFF, 0x81});
        m.cpu.pc = 0x8000;
        m.cpu.sp = 0x00FF;
    }
    void put(uint16_t at, const std::vector<uint8_t>& bytes) {
        for (const uint8_t b : bytes) {
            m.mem.bytes[at++] = b;
        }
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
    CHECK(b.t.write_register("hx", 0x1234) && b.t.read_register("h") == 0x12u && b.t.read_register("x") == 0x34u);
    CHECK(b.t.write_register("h", 0xAB) && b.t.write_register("x", 0xCD) && b.t.read_register("hx") == 0xABCDu);
    CHECK(b.t.write_register("ccr", 0) && b.t.read_register("ccr") == uint64_t{ccr::kOnes});
    CHECK(b.t.write_register("pc", 0x1'8010) && b.t.pc() == 0x8010);
}

TEST(a_call_and_the_way_back) {
    Bench b;
    b.t.step_instruction(1000);
    CHECK(b.t.decode(0x8002).call && b.t.decode(0x8013).ret);
    b.t.step_instruction(1000);
    CHECK_EQ(b.t.pc(), 0x8010u);
    CHECK(b.t.return_addresses() == std::vector<uint64_t>({0x8005}));
    b.t.write_register("sp", 0x00FF);
    CHECK(b.t.return_addresses().empty());
}

TEST(a_device_register_reads_without_side_effects) {
    Bench b;
    std::string error;
    CHECK(b.t.read_device_name("counter.COUNT", error) == 7.0 && b.t.read_device_name("counter.COUNT", error) == 7.0);
    CHECK(!b.t.read_device_name("counter.NONE", error));
    CHECK_EQ(error, "counter.NONE: counter has no register NONE");
    error.clear();
    for (const char* const name : {"counter", "counter.", ".COUNT", ".", "", "none.COUNT"}) {
        CHECK(!b.t.read_device_name(name, error));
        CHECK(error.empty() || std::string_view(name) == "counter.");
        error.clear();
    }
}

// The watch's end is past what 16 bits hold: it was cut to 0, and the watch covered nothing.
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
        CHECK_EQ(stop.pc, 0x8013u);
    }
}
