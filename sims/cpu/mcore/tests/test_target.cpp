// The M·CORE's half of a debugger target.
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "machine_cases.h"
#include "mcore/target.h"
#include "target_contract.h"

using namespace sim::mcore;
using namespace sim::mcore::encode;
using sim::common::TargetStopKind;
using sim::mcore::test::kCode;
using sim::mcore::test::kEngines;
using sim::mcore::test::kRam;

namespace {

constexpr uint32_t kOuter = 0x1100;
constexpr uint32_t kInner = 0x1200;

class Bare final : public Target {
   public:
    explicit Bare(Machine& m) : Target(m, {}, "bare") {
    }
    void reset() override {
        m_.reset(0);
    }
};

// Calls a function that saves r15 and calls another.
struct Debugged {
    explicit Debugged(Engine engine = Engine::Block) : bench(engine) {
        bench.put(kOuter, {subi(0, 4), st(15, 0, 0), bsr(kOuter + 4, kInner), ld(15, 0, 0), addi(0, 4), jmp(15)});
        bench.put(kInner, {addi(2, 1), st(2, 3, 0), jmp(15)});
        bench.start({bsr(kCode, kOuter), movi(4, 9), br(0, 0)}, psr::kS);
        bench.r(0) = kRam + 0x800;
        bench.r(3) = kRam;
        target.emplace(bench.machine);
    }
    test::Bench bench;
    std::optional<Bare> target;
};

}  // namespace

TEST(what_the_debugger_relies_on) {
    for (const Engine engine : kEngines) {
        Debugged d(engine);
        sim::common::test::check_target(*d.target);
    }
}

TEST(registers_by_name) {
    Debugged d;
    Bare& t = *d.target;
    CHECK(t.write_register("r7", 0x1234'5678));
    CHECK(t.read_register("r7") == 0x1234'5678u);
    CHECK(t.write_register("other_r7", 7));
    CHECK_EQ(d.bench.machine.cpu.alternate[7], 7u);
    CHECK(!t.registers().contains("other_r7") && !t.registers().contains("sp"));
    CHECK(t.read_register("sp") == kRam + 0x800);
    CHECK(t.write_register("psr", psr::kS | psr::kC));
    CHECK(t.read_register("psr") == (psr::kS | psr::kC));
    CHECK(t.write_register("vbr", 0x800));
    CHECK_EQ(d.bench.machine.cpu.cr[control::kVbr], 0x800u);
}

// Also from the loop to itself that the machine holds the core in.
TEST(a_written_pc_is_where_it_goes_on) {
    for (const Engine engine : kEngines) {
        Debugged d(engine);
        d.target->run_until(10'000);
        CHECK(d.bench.machine.spinning());
        CHECK_EQ(d.bench.r(2), 1u);
        CHECK(d.target->write_register("pc", kCode + 1));
        CHECK_EQ(d.target->pc(), kCode);
        d.target->run_until(20'000);
        CHECK_EQ(d.bench.r(2), 2u);
    }
}

TEST(calls_and_the_way_back) {
    Debugged d;
    Bare& t = *d.target;
    CHECK(t.decode(kCode).call && t.decode(kOuter + 10).ret && !t.decode(kOuter).call);
    CHECK(!t.decode(kCode + 1).valid);
    for (int i = 0; i < 4; ++i) {
        t.step_instruction(1000);
    }
    CHECK_EQ(t.pc(), kInner);
    CHECK(!t.interrupted());
    CHECK(t.return_addresses() == std::vector<uint64_t>({kOuter + 6, kCode + 2}));
}

TEST(a_step_into_an_exception) {
    Debugged d;
    d.bench.machine.mem.write(kRam + 0x100, 2, trap(0));
    CHECK(d.target->write_register("pc", kRam + 0x100));
    CHECK(d.target->write_register("psr", psr::kS | psr::kEe));
    d.target->step_instruction(1000);
    CHECK(d.target->interrupted());
    CHECK_EQ(d.target->pc(), test::kHandlers + test::kHandlerSize * vector::kTrap0);
}

TEST(a_watch_on_one_byte) {
    for (const Engine engine : kEngines) {
        Debugged d(engine);
        uint64_t at = 0;
        d.target->add_data_watch(kRam + 3, kRam + 4, false, true, [&at](uint64_t address, uint8_t value, bool) {
            at = address;
            return value == 1;
        });
        CHECK(d.target->run_until(10'000).kind == TargetStopKind::DataWatch);
        CHECK_EQ(at, kRam + 3);
        CHECK_EQ(d.target->pc(), kInner + 4);
    }
}

TEST(a_profile) {
    Debugged d;
    std::string error;
    CHECK(!d.target->write_profile("/nowhere/at/all", error) && error == "nothing was recorded");
    CHECK(d.target->set_profiling(true));
    d.target->run_until(10'000);
    CHECK_EQ(d.target->profile_status()["recording"], true);
    CHECK(d.target->profile_status()["instructions"].get<int>() > 9);
    CHECK(d.target->profile_status()["accesses"].get<int>() == 1);  // (the stack's are not recorded)
    CHECK_EQ(d.target->firmware().size(), 64u);
    d.target.reset();
    CHECK(d.bench.machine.recorder() == nullptr);  // it went with the target
}
