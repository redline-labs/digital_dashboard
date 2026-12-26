// The C166's half of a debugger target.
#include <initializer_list>
#include <memory>
#include <vector>

#include "c166/target.h"
#include "mctest/test.h"
#include "target_contract.h"

using namespace sim::c166;
using sim::common::TargetStopKind;

namespace {

constexpr uint32_t kMain = kFlashBase + 0x400, kSub = kFlashBase + 0x600;

void code(Machine& m, uint32_t address, std::initializer_list<uint16_t> words) {
    std::vector<uint8_t> bytes;
    for (const uint16_t w : words) {
        bytes.push_back(uint8_t(w));
        bytes.push_back(uint8_t(w >> 8));
    }
    m.load_flash(address, bytes);
}

class Bare final : public Target {
   public:
    explicit Bare(Machine& m) : Target(m, {}, "bare") {
    }
    void reset() override {
        m_.reset();
    }
};

struct Bench {
    Machine m{MachineConfig{}};
    std::unique_ptr<Bare> made;

    Bench() {
        code(m, kFlashBase, {0x00EA, 0x0400});               // jmpa main
        code(m, kMain, {0x1108, 0x00CA, 0x0600, 0xFF0D});    // add r1, #1; calla sub; jmpr $
        code(m, kSub, {0xF1F6, 0xD000, 0x00CB});             // mov 0D000h, r1; ret
        m.reset();
        made = std::make_unique<Bare>(m);
    }
    Bare& t() {
        return *made;
    }
};

}  // namespace

TEST(what_the_debugger_relies_on) {
    Bench b;
    sim::common::test::check_target(b.t());
}

TEST(registers_by_name) {
    Bench b;
    CHECK(b.t().write_register("r7", 0x1234));
    CHECK(b.t().read_register("rl7") == 0x34u && b.t().read_register("rh7") == 0x12u);
    CHECK(!b.t().read_register("rl8") && !b.t().write_register("rl7", 1) && !b.t().read_register("r16"));
    CHECK(!b.t().registers().contains("rl7"));
    CHECK(b.t().write_register("pc", 0xFF00'0000u | (kSub + 1)));  // 24 bits, even
    CHECK_EQ(b.t().pc(), kSub);
}

TEST(a_call_and_the_way_back) {
    Bench b;
    b.t().step_instruction(1000);
    CHECK_EQ(b.t().pc(), kMain);
    b.t().step_instruction(1000);
    CHECK(b.t().decode(b.t().pc()).call && b.t().decode(kSub + 4).ret);
    b.t().step_instruction(1000);
    CHECK_EQ(b.t().pc(), kSub);
    CHECK(!b.t().interrupted());
    CHECK(b.t().return_addresses() == std::vector<uint64_t>({kMain + 6}));
    CHECK(!b.t().decode(kMain + 1).valid);
}

TEST(a_watch_on_one_byte) {
    Bench b;
    uint64_t at = 0;
    b.t().add_data_watch(0xD001, 0xD002, false, true, [&at](uint64_t address, uint8_t, bool) {
        at = address;
        return true;
    });
    CHECK(b.t().run_until(b.t().now() + 1000).kind == TargetStopKind::DataWatch);
    CHECK_EQ(at, 0xD001u);
}

TEST(near_and_far_pointers) {
    Bench b;
    CHECK(b.t().write_register("dpp1", 0x305));
    CHECK_EQ(b.t().data_address(0x4123), (0x305u << 14) + 0x123);
    CHECK_EQ(b.t().pointed_to(0x4123, 2), (0x305u << 14) + 0x123);
    CHECK_EQ(b.t().pointed_to(0x0305'0123, 4), (0x305u << 14) + 0x123);
}

TEST(a_profile_that_was_not_recorded_or_cannot_be_written) {
    Bench b;
    std::string error;
    CHECK(!b.t().write_profile("/nowhere/at/all", error) && error == "nothing was recorded");
    CHECK(b.t().set_profiling(true));
    b.t().run_until(b.t().now() + 100);
    CHECK_EQ(b.t().profile_status()["recording"], true);
    CHECK(b.t().profile_status()["instructions"].get<int>() > 3);
    CHECK(!b.t().write_profile("/nowhere/at/all", error) && error == "cannot write /nowhere/at/all");
    b.made.reset();
    CHECK(b.m.recorder() == nullptr);  // the recorder went with the target
    CHECK_EQ(firmware_hash(b.m.core()).size(), 64u);
}
