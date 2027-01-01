// The reset block: its registers, every cause, the supply, the pin, and what a reset keeps.
#include <algorithm>
#include <ranges>
#include <utility>

#include "mctest/test.h"
#include "system_bench.h"

using namespace sim;
using namespace sim::sc560002;
using namespace sim::mcore::encode;
using mcore::BadAccessKind;
using sim::sc560002::test::kCode;
using sim::sc560002::test::kHandler;
using sim::sc560002::test::SystemBench;

namespace {

constexpr uint32_t kRcr = map::kReset;
constexpr uint32_t kRsr = map::kReset + 1;
constexpr uint32_t kSoftReset = 0x80;
constexpr uint32_t kOtherTable = 0x6000;  // a vector table that is not at 0
constexpr uint32_t kData = map::kRam + 0x100;

// Ticks every kPeriod from a write until a reset, and remembers when it was reset.
class Ticker final : public mcore::Device {
   public:
    static constexpr uint32_t kBase = map::kSci;
    static constexpr uint64_t kPeriod = 100;

    Ticker() : Device("ticker", common::Timing::Timed) {
    }

    uint32_t read(uint32_t, unsigned) override {
        return uint32_t(ticks);
    }
    void write(uint32_t, unsigned, uint32_t) override {
        next_ = machine_->now() + kPeriod;
    }
    uint64_t next_event() const override {
        return next_;
    }
    void sync(uint64_t now) override {
        for (; next_ <= now; next_ += kPeriod) {
            ticks++;
        }
    }
    void reset() override {
        next_ = kNever;
        resets.push_back(machine_->now());
    }

    uint64_t ticks = 0;
    std::vector<uint64_t> resets;

   private:
    uint64_t next_ = kNever;
};

// A supply that fails at a time.
class FailingSupply final : public common::Timed {
   public:
    FailingSupply(uint64_t at, common::Net<bool>& good) : Timed("supply", common::Timing::Timed), at_(at), good_(good) {
    }

    uint64_t next_event() const override {
        return at_;
    }
    void sync(uint64_t now) override {
        if (now >= at_) {
            at_ = kNever;
            good_.set(false, now);
        }
    }

   private:
    uint64_t at_;
    common::Net<bool>& good_;
};

struct ResetBench : SystemBench {
    ResetBench() : SystemBench(mcore::Engine::Block, {{kOtherTable, {0, kCode}}}) {
        reset->connect_power_good(power_good, [this] { return salt++; });
        reset->on_event = [this](ResetEvent event, uint8_t cause) { events.emplace_back(event, cause); };
    }

    uint32_t cause() {
        return read(kRsr, 1);
    }

    common::Net<bool> power_good{true};
    uint32_t salt = 1;
    std::vector<std::pair<ResetEvent, uint8_t>> events;
};

}  // namespace

// ---------------------------------------------------------------------- registers

TEST(registers) {
    ResetBench b;
    CHECK_EQ(b.cause(), uint32_t{ResetController::kPor});
    b.write(kRcr, 0x00FF'FFFF);  // RSR and the two bytes after it take no write
    CHECK_EQ(b.read(kRcr), 0x0008'0000u);
    b.write(kRcr, 0x7F, 1);
    CHECK_EQ(b.read(kRcr, 1), 0x40u);
    b.run_ticks(1000);
    CHECK(b.events.empty());  // none of those bits resets
    b.machine.reset(0);
    CHECK_EQ(b.read(kRcr, 2), 0x0008u);
    CHECK_EQ(b.bad(), 0u);
}

TEST(past_the_registers) {
    ResetBench b;
    b.write(kRcr + 0xC, 0x1122'3344);
    CHECK_EQ(b.read(kRcr + 0xC), 0x1122'3344u);
    CHECK_EQ(b.bad(), 0u);
    b.write(kRcr + 0xD, 0x5566'7788);
    CHECK_EQ(b.read(kRcr + 0xD, 2), 0x5566u);
    b.write(kRcr + 0xF, 0x99AA, 2);
    CHECK_EQ(b.read(kRcr + 0xF, 1), 0x99u);
    CHECK_EQ(b.bad(BadAccessKind::PastBlock), 2u);
    CHECK_EQ(b.cause(), uint32_t{ResetController::kPor});

    CHECK_EQ(b.read(kRsr + 0x1000, 1), uint32_t{ResetController::kPor});  // the window repeats the block
    CHECK_EQ(b.bad(BadAccessKind::BeyondRegisters), 1u);
}

// ---------------------------------------------------------------------- causes

TEST(software_reset) {
    ResetBench b;
    b.reset->reset_vbr = kOtherTable;
    b.write(kData, 0x1234'5678);
    b.machine.set_pc(kHandler);
    b.write(kRcr, kSoftReset, 1);
    CHECK_EQ(b.machine.cpu.pc, kHandler);  // not before the next instruction
    b.run_ticks(0);
    CHECK_EQ(b.machine.cpu.pc, kCode);
    CHECK_EQ(b.cause(), uint32_t{ResetController::kSoft});
    CHECK_EQ(b.read(kRcr, 1), 0u);
    CHECK_EQ(b.read(kData), 0x1234'5678u);
    CHECK(b.events == (std::vector{std::pair{ResetEvent::Reset, ResetController::kSoft}}));
}

TEST(cause_is_of_the_last_reset_alone) {
    ResetBench b;
    b.write(kData, 0x1234'5678);
    b.run_ticks(3000);
    const uint64_t now = b.machine.now();
    for (const uint8_t cause : {ResetController::kLoc, ResetController::kWdr, ResetController::kExt}) {
        b.reset->pulse_reset(cause);
        CHECK_EQ(b.cause(), uint32_t{cause});
    }
    CHECK_EQ(b.machine.now(), now);  // time goes on
    CHECK_EQ(b.read(kData), 0x1234'5678u);
}

TEST(reset_out_pulses_after_the_reset) {
    ResetBench b;
    std::vector<std::pair<bool, uint32_t>> levels;
    b.reset->reset_out().listen([&](bool level, uint64_t) { levels.emplace_back(level, b.cause()); });
    b.reset->pulse_reset(ResetController::kExt);
    CHECK_EQ(levels.size(), 2u);
    CHECK(levels.front() == std::pair(true, uint32_t{ResetController::kExt}));
    CHECK(levels.back() == std::pair(false, uint32_t{ResetController::kExt}));
}

TEST(fault_point) {
    using Reset = ResetController;
    for (const auto& [effect, cause] :
         {std::pair{"ext", Reset::kExt}, std::pair{"loc", Reset::kLoc}, std::pair{"lol", Reset::kLol},
          std::pair{"wdr", Reset::kWdr}, std::pair{"soft", Reset::kSoft}}) {
        ResetBench b;
        b.faults.attach(test::fault("soc.reset.pulse", effect, test::once(1)));
        b.faults.commit();
        b.faults.tick(0.5, common::FaultPhase::Resets);
        CHECK(b.events.empty());
        b.faults.tick(1, common::FaultPhase::Resets);
        b.faults.tick(2, common::FaultPhase::Resets);
        CHECK_EQ(b.events.size(), 1u);
        CHECK_EQ(b.cause(), uint32_t{cause});
    }
}

TEST(reset_pin) {
    ResetBench b;
    uint64_t due = b.machine.now() + 5000;
    b.reset->connect_external_reset([&due] { return due; }, [&due] { due = kNever; });
    b.run_ticks(4000);
    CHECK(b.events.empty());
    b.run_ticks(2000);
    CHECK_EQ(b.cause(), uint32_t{ResetController::kExt});
    CHECK_EQ(b.events.size(), 1u);
}

// ---------------------------------------------------------------------- the hold of a software reset

TEST(software_reset_holds_the_core) {
    ResetBench b;
    constexpr uint64_t kHold = 360;
    b.reset->soft_reset_hold = [] { return kHold; };
    b.write(kRcr, kSoftReset, 1);
    const uint64_t at = b.machine.now();
    b.machine.run_until(at);
    CHECK(!b.machine.powered);
    b.machine.run_until(at + kHold - 1);
    CHECK(!b.machine.powered);
    const auto held = b.machine.snapshot();
    b.machine.run_until(at + kHold + 1);
    CHECK(b.machine.powered);
    CHECK_EQ(b.cause(), uint32_t{ResetController::kSoft});
    b.reset->pulse_reset(ResetController::kExt);  // no hold
    CHECK(b.machine.powered);

    b.machine.restore(held);
    CHECK(!b.machine.powered);
    b.machine.run_until(at + kHold + 1);
    CHECK_EQ(b.cause(), uint32_t{ResetController::kSoft});

    // A power cycle ends it.
    b.machine.restore(held);
    b.power_good.set(false, b.machine.now());
    b.power_good.set(true, b.machine.now());
    CHECK_EQ(b.cause(), uint32_t{ResetController::kPor});
    b.run_ticks(2 * kHold);
    CHECK_EQ(b.cause(), uint32_t{ResetController::kPor});
}

// The devices stop when a reset begins, and are reset again when it ends.
TEST(devices_are_held_with_the_core) {
    ResetBench b;
    const auto ticker = std::make_shared<Ticker>();
    b.machine.add(ticker, {.base = Ticker::kBase, .size = 4});
    constexpr uint64_t kHold = 900;
    b.reset->soft_reset_hold = [] { return kHold; };

    b.write(Ticker::kBase, 0);
    b.run_ticks(10 * Ticker::kPeriod + 50);
    b.power_good.set(false, b.machine.now());
    const uint64_t cut = b.machine.now();
    b.run_ticks(40 * Ticker::kPeriod);
    CHECK_EQ(ticker->ticks, 10u);
    b.power_good.set(true, b.machine.now());
    CHECK(b.machine.powered);
    CHECK(ticker->resets == (std::vector{cut, b.machine.now()}));

    ticker->ticks = 0;
    ticker->resets.clear();
    b.write(Ticker::kBase, 0);
    b.run_ticks(2 * Ticker::kPeriod + 50);
    b.write(kRcr, kSoftReset, 1);
    const uint64_t request = b.machine.now();
    b.machine.run_until(request + kHold + 1);
    CHECK(b.machine.powered);
    CHECK_EQ(ticker->ticks, 2u);
    CHECK(ticker->resets == (std::vector{request, request + kHold}));
}

// ---------------------------------------------------------------------- the supply

TEST(power_on_leaves_the_ram_undefined) {
    ResetBench b;
    const auto ram = [&b] {
        std::vector<uint32_t> words;
        for (uint32_t offset = 0; offset < map::kRamSize; offset += 4) {
            words.push_back(b.read(map::kRam + offset));
        }
        return words;
    };
    const auto same = [](const std::vector<uint32_t>& one, const std::vector<uint32_t>& other) {
        return std::ranges::count_if(std::views::iota(size_t{0}, one.size()),
                                     [&](size_t i) { return one[i] == other[i]; });
    };
    const auto cycle = [&b] {
        b.power_good.set(false, b.machine.now());
        CHECK(!b.machine.powered);
        b.power_good.set(true, b.machine.now());
        CHECK_EQ(b.cause(), uint32_t{ResetController::kPor});
    };
    const auto at_first = ram();
    cycle();
    const auto first = ram();
    cycle();
    const auto second = ram();
    CHECK(same(at_first, first) < 10);
    CHECK(same(first, second) < 10);
    b.reset->fill_undefined_ram(1);  // the pattern is the salt's
    CHECK(ram() == first);

    // The cache's arrays have a pattern of their own.
    const mcore::CostState& cache = b.machine.cost.state;
    CHECK_EQ(cache.tags[0], ~b.read(map::kRam + 0x2000));
    CHECK_EQ(cache.tags[1023], ~b.read(map::kRam + 0x2FFC));
    CHECK_EQ(mcore::load_be32(&cache.data[0x3FFC]), ~b.read(map::kRam + 0x7FFC));
    CHECK(std::ranges::all_of(cache.planted, [](auto planted) { return planted != 0; }));
}

TEST(no_reset_without_a_supply) {
    ResetBench b;
    b.power_good.set(false, b.machine.now());
    b.reset->pulse_reset(ResetController::kExt);
    b.reset->enter_bootloader();
    b.run_ticks(10'000);
    CHECK(!b.machine.powered);
    CHECK(!b.reset->in_boot());
    CHECK(b.events.empty());
}

// The supply, which the machine has first, fails at the tick of a pulse at the pin.
TEST(supply_fails_before_the_pin_resets) {
    common::Net<bool> power_good{true};
    mcore::Machine machine;
    machine.mem.add_rom(0, std::vector<uint8_t>(0x1000), "flash");
    machine.mem.add_ram(map::kRam, map::kRamSize, "ram");
    machine.set_code(std::vector<uint8_t>(0x1000, 0x12));
    const uint64_t at = machine.now() + 5000;
    const auto controller = std::make_shared<ResetController>();
    machine.add(std::make_shared<FailingSupply>(at, power_good));
    machine.add(controller, ResetController::placement());
    controller->connect_power_good(power_good, nullptr);
    bool taken = false;
    controller->connect_external_reset([&] { return taken ? kNever : at; }, [&] { taken = true; });
    machine.run_until(at + 100);
    CHECK(!machine.powered);
    CHECK(!taken);
}

// ---------------------------------------------------------------------- a boot loader that is not there

TEST(boot_loader_stops_the_core) {
    ResetBench b;
    b.reset->enter_bootloader();
    CHECK(b.reset->in_boot());
    b.run_ticks(1'000'000);
    CHECK(!b.machine.powered);
    b.reset->pulse_reset(ResetController::kExt);
    CHECK(!b.reset->in_boot());
    CHECK(b.machine.powered);

    b.reset->set_boot_return(0.001);
    b.reset->enter_bootloader();
    b.run_us(999);
    CHECK(b.reset->in_boot());
    b.run_us(2);
    CHECK(!b.reset->in_boot());
    CHECK(b.machine.powered);
    CHECK_EQ(b.cause(), uint32_t{ResetController::kSoft});
    CHECK(b.events == (std::vector<std::pair<ResetEvent, uint8_t>>{{ResetEvent::BootLoaderEntered, 0},
                                                                   {ResetEvent::Reset, ResetController::kExt},
                                                                   {ResetEvent::BootLoaderEntered, 0},
                                                                   {ResetEvent::Reset, ResetController::kSoft}}));

    b.reset->enter_bootloader();
    b.reset->pulse_reset(ResetController::kExt);  // before it would return
    b.run_us(2000);
    CHECK_EQ(b.cause(), uint32_t{ResetController::kExt});

    b.reset->enter_bootloader();
    b.power_good.set(false, b.machine.now());  // nor after a loss of the supply
    CHECK(!b.reset->in_boot());
    b.run_us(2000);
    CHECK(!b.machine.powered);
}
