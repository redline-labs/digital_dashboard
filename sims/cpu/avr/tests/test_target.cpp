// The AVR's half of a debugger target.
#include <array>

#include "avr/target.h"
#include "mctest/test.h"
#include "target_contract.h"

using namespace sim::avr;
using sim::common::TargetStopKind;

namespace {

class Bare final : public Target {
   public:
    explicit Bare(Machine& m) : Target(m, {}) {
    }
    void reset() override {
        m_.reset();
    }
};

struct Bench {
    Machine m{MachineConfig{}};
    Bare t{m};

    Bench() {
        // ldi r16, 5; rcall 3; rjmp .; 3: sts 0x08FF, r16 (the SRAM's last byte); ret
        constexpr std::array<uint8_t, 12> kCode{0x05, 0xE0, 0x01, 0xD0, 0xFF, 0xCF,
                                                0x00, 0x93, 0xFF, 0x08, 0x08, 0x95};
        m.load_flash(kCode);
        m.reset();
        t.write_register("sp", 0x8F0);
    }
};

}  // namespace

TEST(what_the_debugger_relies_on) {
    Bench b;
    sim::common::test::check_target(b.t);
}

TEST(registers_by_name) {
    Bench b;
    CHECK(b.t.write_register("X", 0x1234) && b.t.write_register("r31", 0xAB) && b.t.write_register("sreg", 0x80));
    CHECK(b.t.read_register("r26") == 0x34u && b.t.read_register("r27") == 0x12u && b.t.read_register("Z") == 0xAB00u);
    CHECK(b.t.read_register("sreg") == 0x80u && b.t.read_register("sp") == 0x8F0u);
    CHECK(b.t.write_register("pc", 0x6));  // in bytes
    CHECK_EQ(b.m.cpu().pc, 3u);
}

TEST(a_call_and_the_way_back) {
    Bench b;
    b.t.step_instruction(100);
    CHECK_EQ(b.t.pc(), 2u);
    CHECK(b.t.decode(2).call && !b.t.decode(2).ret && b.t.decode(10).ret && b.t.decode(6).length == 4);
    b.t.step_instruction(100);
    CHECK_EQ(b.t.pc(), 6u);
    CHECK(b.t.return_addresses() == std::vector<uint64_t>({4}));
    CHECK_EQ(b.t.stack_pointer(), kDataBase + 0x8EE);
}

TEST(a_pointer_is_into_the_data_space) {
    Bench b;
    CHECK_EQ(b.t.pointed_to(0x39B, 2), kDataBase + 0x39B);
    CHECK_EQ(b.t.data_address(uint64_t(-2)), kDataBase + 0xFFFE);  // what is before 0 wraps, as the pointer does
}

TEST(asleep_time_passes_and_nothing_is_stepped) {
    Bench b;
    b.m.load_flash(std::array<uint8_t, 2>{0x88, 0x95});  // sleep, with nothing to wake it
    b.m.set_sleep_enabled(true);
    b.t.step_instruction(100);
    CHECK(b.t.stepped());
    const uint64_t t = b.t.now();
    CHECK(b.t.step_instruction(50).kind == TargetStopKind::Time);
    CHECK(!b.t.stepped());
    CHECK_EQ(b.t.now(), t + 50);
}

TEST(memory_has_edges) {
    Bench b;
    uint8_t byte = 0;
    CHECK(b.t.peek(0, &byte, 1) && byte == 0x05);
    CHECK(b.t.peek(0x7FFF, &byte, 1) && !b.t.peek(0x8000, &byte, 1));
    CHECK(b.t.poke(kDataBase + 0x8FF, &byte, 1) && !b.t.poke(kDataBase + 0x900, &byte, 1));
    CHECK(!b.t.poke(0, &byte, 1) && !b.t.peek(kDataBase - 1, &byte, 1) && !b.t.peek(kEepromBase, &byte, 1));
    CHECK(!b.t.decode(1).valid && !b.t.decode(0x8000).valid && b.t.decode(0x7FFE).valid);
}

TEST(a_watch_on_the_last_byte_and_ones_where_no_data_is) {
    Bench b;
    uint64_t at = 0;
    const auto note = [&at](uint64_t address, uint8_t, bool) {
        at = address;
        return true;
    };
    // the flash (it is not data), and past the data space
    b.t.add_data_watch(0, 0x8000, true, true, note);
    b.t.add_data_watch(kDataBase + 0x1'0000, kDataBase + 0x2'0000, true, true, note);
    b.t.add_data_watch(kDataBase + 0x10, kDataBase + 0x10, true, true, note);  // empty
    CHECK(b.t.run_until(b.t.now() + 100).kind == TargetStopKind::Time);
    CHECK_EQ(at, 0u);
    b.m.reset();
    b.t.write_register("sp", 0x8F0);
    const int id = b.t.add_data_watch(kDataBase + 0x8FF, kDataBase + 0x900, false, true, note);
    CHECK(b.t.run_until(b.t.now() + 100).kind == TargetStopKind::DataWatch);
    CHECK_EQ(at, kDataBase + 0x8FF);
    CHECK_EQ(b.t.pc(), 10u);
    b.t.remove_data_watch(id);
    CHECK(b.t.run_until(b.t.now() + 100).kind == TargetStopKind::Time);
}
