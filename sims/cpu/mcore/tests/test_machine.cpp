// The machine around the core: time, the events of its devices, interrupts, what an access ends in, the MPU, snapshots,
// watches and hooks. What an instruction or an exception does is test_cpu.cpp's and test_exceptions.cpp's.
#include <algorithm>
#include <functional>
#include <optional>
#include <stdexcept>
#include <utility>

#include "machine_cases.h"
#include "mcore/cache.h"
#include "mcore/recorder.h"

using namespace sim::mcore;
using namespace sim::mcore::encode;
using namespace sim::mcore::test;
using sim::kNever;
using sim::common::Timing;

namespace {

constexpr uint32_t kDevice = 0x80'0000;
constexpr uint32_t kOther = 0x81'0000;
constexpr uint32_t kHole = 0x1000'0000;  // nothing is there
constexpr uint32_t kSup = psr::kS | psr::kEe;
constexpr uint32_t kPage = 0x1000;  // a device of this size takes the fast way

// Keeps every access.
class Logging final : public Device {
   public:
    struct Access {
        bool write;
        uint32_t offset;
        unsigned size;
        uint32_t value;
    };
    explicit Logging(uint32_t size) : Device("logging"), bytes(size) {
    }

    uint32_t read(uint32_t offset, unsigned size) override {
        const uint32_t value = bytes.get(offset, size);
        log.push_back({false, offset, size, value});
        return value;
    }
    void write(uint32_t offset, unsigned size, uint32_t value) override {
        log.push_back({true, offset, size, value});
        bytes.put(offset, size, value);
    }

    RegisterBytes bytes;
    std::vector<Access> log;
};

// Any access sets its event.
class ArmedByAccess final : public Device {
   public:
    static constexpr uint32_t kValue = 0x5A5A'1234;

    ArmedByAccess() : Device("armed", Timing::Timed) {
    }
    uint64_t next_event() const override {
        return event_;
    }
    void sync(uint64_t now) override {
        if (now >= event_) {
            event_ = kNever;
        }
    }
    uint32_t read(uint32_t, unsigned) override {
        event_ = machine_->now() + 100'000;
        return kValue;
    }
    void write(uint32_t, unsigned, uint32_t value) override {
        event_ = machine_->now() + 100'000;
        written.push_back(value);
    }

    std::vector<uint32_t> written;

   private:
    uint64_t event_ = kNever;
};

// A store sets the core's clock, in MHz.
class ClockPort final : public Silent {
   public:
    ClockPort() : Silent("clock") {
    }
    void write(uint32_t, unsigned, uint32_t value) override {
        machine_->set_core_clock(uint64_t{value} * 1'000'000);
    }
};

bool throws_out_of_range(const std::function<void()>& call) {
    try {
        call();
    } catch (const std::out_of_range&) {
        return true;
    }
    return false;
}

}  // namespace

// ---------------------------------------------------------------------- time

TEST(core_clock) {
    Machine m;
    std::vector<uint64_t> told;
    m.on_core_clock = [&](uint64_t hz) { told.push_back(hz); };
    CHECK_EQ(m.ticks_per_core_cycle(), 3u);

    m.cpu.cycles = 2000;
    CHECK_EQ(m.now(), 6000u);
    m.set_core_clock(24'000'000);
    CHECK_EQ(m.now(), 6000u);
    CHECK_EQ(m.ticks_per_core_cycle(), 10u);
    m.cpu.cycles += 200;
    CHECK_EQ(m.now(), 8000u);

    m.set_core_clock(24'000'000);  // no change
    m.set_core_clock(7'000'000);   // 34.3 ticks
    CHECK_EQ(m.ticks_per_core_cycle(), 34u);
    CHECK_EQ(m.core_hz(), 240'000'000u / 34);
    CHECK(told == (std::vector<uint64_t>{24'000'000, 240'000'000 / 34}));
}

TEST(set_time) {
    for (const uint32_t percent : {100u, 157u, 400u}) {
        Machine m({.cycle_scale_percent = percent});
        m.set_time(1'200'000);
        CHECK_EQ(m.now(), 1'200'000u);
        m.set_time(60'000);
        CHECK_EQ(m.now(), 60'000u);
    }
}

// The quantum was planned at the old rate: the alarm is still on time, whether the core runs or waits.
TEST(clock_change_keeps_events_on_time) {
    constexpr uint64_t kAt = 100'000;
    constexpr uint64_t kLongestInstruction = 4 * 20;  // ticks: a br, uncached, at 12 MHz
    for (const Engine engine : kEngines) {
        for (const uint16_t then : {movi(4, 1), doze()}) {
            Bench b(engine);
            b.start({movi(2, 12), st(2, 3, 0), then, br(6, 4)}, kSup | psr::kIe);
            b.r(3) = kDevice;
            auto alarm = std::make_shared<Alarm>(kAt);
            b.machine.add(std::make_shared<ClockPort>(), {kDevice, 0x10});
            b.machine.add(alarm);
            b.machine.run_until(2 * kAt);
            CHECK_EQ(b.machine.core_hz(), 12'000'000u);
            CHECK(alarm->fired_at >= kAt && alarm->fired_at < kAt + kLongestInstruction);
            CHECK(b.machine.now() >= 2 * kAt);
        }
    }
}

// A defect of a model that the run has to get past: an event that is still due after it.
TEST(device_that_stays_due) {
    struct Stuck final : Silent {
        Stuck() : Silent("stuck", Timing::Timed) {
        }
        uint64_t next_event() const override {
            return 1000;
        }
        void sync(uint64_t) override {
            ++syncs;
        }
        int syncs = 0;
    };
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({movi(5, 1), br(2, 0)}, psr::kS);
        auto stuck = std::make_shared<Stuck>();
        auto alarm = std::make_shared<Alarm>(500'000);
        b.machine.add(stuck);
        b.machine.add(alarm);
        int quanta = 0;
        b.machine.on_quantum = [&](const Stop&) { ++quanta; };
        b.machine.run_until(1'000'000);
        CHECK(quanta < 100);
        CHECK(stuck->syncs > 2);
        CHECK(alarm->fired_at >= 500'000 && alarm->fired_at < 500'000 + 3 * 4);
    }
}

// ---------------------------------------------------------------------- accesses that end the quantum

TEST(access_that_moves_an_event) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({movi(5, 1), ld(2, 3, 0), movi(5, 2), br(6, 6)}, psr::kS);
        b.machine.add(std::make_shared<ArmedByAccess>(), {kDevice, kPage});
        b.r(3) = kDevice;
        std::vector<Stop> ends;
        b.machine.on_quantum = [&](const Stop& stop) { ends.push_back(stop); };
        CHECK_EQ(b.run(), kNoException);
        CHECK_EQ(b.r(2), ArmedByAccess::kValue);
        CHECK_EQ(b.r(5), 2u);
        CHECK(!ends.empty() && ends[0].kind == StopKind::Event && ends[0].pc == kCode + 2);
    }
}

// All of the words are moved first.
TEST(multiple_access_that_moves_an_event) {
    for (const Engine engine : kEngines) {
        for (const bool store : {false, true}) {
            Bench b(engine);
            b.start({store ? stq(3) : ldq(3), movi(8, 1), br(4, 4)}, psr::kS);
            auto device = std::make_shared<ArmedByAccess>();
            b.machine.add(device, {kDevice, kPage});
            b.r(3) = kDevice;
            for (uint32_t n = 4; n < 8; ++n) {
                b.r(n) = 0x100 + n;
            }
            CHECK_EQ(b.run(), kNoException);
            CHECK_EQ(b.r(8), 1u);
            if (store) {
                CHECK(device->written == (std::vector<uint32_t>{0x104, 0x105, 0x106, 0x107}));
            } else {
                CHECK(std::ranges::all_of(b.machine.cpu.r.begin() + 4, b.machine.cpu.r.begin() + 8,
                                          [](uint32_t r) { return r == ArmedByAccess::kValue; }));
            }
        }
    }
}

// The register is written too where the access is checked, here for a hook: on the device, and on RAM after it.
TEST(checked_load_writes_its_register) {
    constexpr uint32_t kHooked = kRam + 0x2000;
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({ld(2, 3, 0), ld(4, 6, 0), movi(5, 7), br(6, 6)}, psr::kS);
        b.machine.add(std::make_shared<ArmedByAccess>(), {kDevice, kPage});
        std::vector<uint32_t> seen;
        const auto hook = [&](Machine&, const Machine::DataAccess& access) { seen.push_back(access.value); };
        b.machine.on_data(kDevice, kDevice + 4, access::kRead, hook);
        b.machine.on_data(kHooked, kHooked + 4, access::kRead, hook);
        b.machine.mem.write(kHooked, 4, 0xCAFE'F00D);
        b.r(3) = kDevice;
        b.r(6) = kHooked;
        CHECK_EQ(b.run(), kNoException);
        CHECK_EQ(b.r(2), ArmedByAccess::kValue);
        CHECK_EQ(b.r(4), 0xCAFE'F00Du);
        CHECK_EQ(b.r(5), 7u);
        CHECK(seen == (std::vector<uint32_t>{ArmedByAccess::kValue, 0xCAFE'F00D}));
    }
}

// ---------------------------------------------------------------------- loops that poll

namespace {

// Reads 0 until one time, kFirst until another, then kFirst | kDone, and says so.
class Polled final : public Silent {
   public:
    static constexpr uint32_t kFirst = 0x100;
    static constexpr uint32_t kDone = 0x200;

    explicit Polled(bool says_stable) : Silent("polled"), says_stable_(says_stable) {
    }
    uint32_t read(uint32_t offset, unsigned) override {
        ++reads;
        read_at_ = machine_->now();
        return offset != 0 ? 0 : read_at_ < 3000 ? 0 : read_at_ < 7000 ? kFirst : kFirst | kDone;
    }
    uint64_t read_stable_until(uint32_t offset, unsigned) const override {
        return !says_stable_ || offset != 0 ? 0 : read_at_ < 3000 ? 3000 : read_at_ < 7000 ? 7000 : kNever;
    }

    int reads = 0;

   private:
    bool says_stable_;
    uint64_t read_at_ = 0;
};

// What a pass that was skipped and not accounted for would change
struct PollRun {
    CpuState cpu;
    CostState cost;
    Machine::FirstSpin spin;
    uint64_t device_accesses;
    std::vector<std::pair<uint64_t, uint32_t>> accesses;  // when, and the value
    uint64_t skipped;
    int reads;
};

PollRun run_poll(Engine engine, std::vector<uint16_t> loop, bool says_stable, uint64_t slice) {
    Bench b(engine);
    loop.push_back(movi(5, 7));
    loop.push_back(br(0, 0));
    b.start(loop, psr::kS);
    auto device = std::make_shared<Polled>(says_stable);
    b.machine.add(device, {kDevice, kPage});
    b.r(4) = kDevice;
    PollRun run{};
    b.machine.on_device_access = [&](uint32_t, unsigned, bool, uint32_t value) {
        run.accesses.emplace_back(b.machine.cpu.cycles, value);
    };
    for (uint64_t t = 0; t < 20'000;) {
        b.machine.run_until(t = std::min<uint64_t>(t + slice, 20'000));
    }
    run.cpu = b.machine.cpu;
    run.cost = b.machine.cost.state;
    run.spin = b.machine.first_spin();
    run.device_accesses = b.machine.records().device_accesses;
    run.skipped = b.machine.skipped_passes();
    run.reads = device->reads;
    return run;
}

void check_same(const PollRun& a, const PollRun& b) {
    CHECK_EQ(a.cpu.cycles, b.cpu.cycles);
    CHECK_EQ(a.cpu.pc, b.cpu.pc);
    CHECK(a.cpu.r == b.cpu.r);
    CHECK_EQ(a.cpu.c, b.cpu.c);
    CHECK(a.cost == b.cost);
    CHECK_EQ(a.spin.at, b.spin.at);
    CHECK_EQ(a.device_accesses, b.device_accesses);
    CHECK(a.accesses == b.accesses);
}

const std::vector<uint16_t> kPollLoop = {ldh(7, 4, 0), bgeni(11, 9), tst(7, 11), bf(6, 0)};
const std::vector<uint16_t> kCountingLoop = {ldh(7, 4, 0), addi(6, 1), bgeni(11, 9), tst(7, 11), bf(8, 0)};

}  // namespace

TEST(poll_loop_is_skipped_and_nothing_differs) {
    for (const uint64_t slice : {uint64_t{1'000'000}, uint64_t{97}, uint64_t{7}}) {
        const PollRun every = run_poll(Engine::Interpreter, kPollLoop, true, slice);
        CHECK_EQ(every.cpu.r[5], 7u);
        CHECK_EQ(every.skipped, 0u);
        CHECK(every.accesses.size() > 250);
        for (const Engine engine : {Engine::Block, Engine::Jit}) {
            const PollRun run = run_poll(engine, kPollLoop, true, slice);
            check_same(run, every);
            if (slice > 1000) {
                CHECK(run.reads < 10);
                CHECK(run.skipped + 10 > run.device_accesses);
            } else if (slice > 10) {
                CHECK(run.skipped > 0);
            }
        }
    }
}

// A pass that differs from the one before, and a register that does not say it is stable
TEST(loop_that_is_not_skipped) {
    for (const bool counts : {true, false}) {
        const std::vector<uint16_t>& loop = counts ? kCountingLoop : kPollLoop;
        const PollRun every = run_poll(Engine::Interpreter, loop, counts, 1'000'000);
        for (const Engine engine : {Engine::Block, Engine::Jit}) {
            const PollRun run = run_poll(engine, loop, counts, 1'000'000);
            check_same(run, every);
            CHECK_EQ(run.skipped, 0u);
            CHECK_EQ(run.reads, every.reads);
        }
    }
}

// ---------------------------------------------------------------------- interrupts

namespace {

struct InterruptRun {
    CpuState cpu;
    CostState cost;
    std::vector<std::pair<uint32_t, uint64_t>> entries;
    std::vector<uint64_t> returns;
    std::vector<uint64_t> raised_at;
    size_t acknowledged;
};

// A program that masks and unmasks the interrupts, with one that is due so often that it comes at every place.
InterruptRun run_interrupts(Engine engine, uint64_t slice) {
    constexpr uint32_t kVector = 40;
    constexpr uint64_t kEnd = 60'000;
    Bench b(engine);
    b.put(kHandlers + kHandlerSize * kVector, {st(7, 6, 0), addi(8, 1), rte()});
    b.start({psrclr(kIe), addi(4, 1), addi(4, 1), psrset(kIe), addi(5, 1), mfcr(9, 0), mtcr(9, 0), addi(5, 1),
             br(16, 0)},
            kSup | psr::kIe | psr::kFe);
    auto controller = std::make_shared<OneSource>(kVector);
    auto flag = std::make_shared<PeriodicFlag>(61, *controller);
    b.machine.add(controller);
    b.machine.set_interrupt_controller(controller.get());
    b.machine.add(flag, {kOther, 0x10});
    b.r(6) = kOther;
    InterruptRun run{};
    b.machine.on_exception = [&](uint32_t v, bool, uint32_t) { run.entries.emplace_back(v, b.machine.cpu.cycles); };
    b.machine.on_return = [&](bool, uint32_t) { run.returns.push_back(b.machine.cpu.cycles); };
    for (uint64_t t = 0; t < kEnd;) {
        b.machine.run_until(t = std::min(t + slice, kEnd));
    }
    run.cpu = b.machine.cpu;
    run.cost = b.machine.cost.state;
    run.raised_at = flag->raised_at;
    run.acknowledged = flag->acknowledged;
    return run;
}

}  // namespace

// Wherever the run is cut and whatever the engine, each interrupt comes at the same cycle.
TEST(interrupts_come_at_the_same_cycle) {
    const InterruptRun whole = run_interrupts(Engine::Interpreter, 1'000'000);
    CHECK(whole.entries.size() > 200);
    CHECK_EQ(whole.acknowledged, whole.returns.size());
    for (const uint64_t slice : {uint64_t{1'000'000}, uint64_t{997}, uint64_t{13}}) {
        for (const Engine engine : kEngines) {
            const InterruptRun run = run_interrupts(engine, slice);
            CHECK_EQ(run.cpu.cycles, whole.cpu.cycles);
            CHECK_EQ(run.cpu.pc, whole.cpu.pc);
            CHECK_EQ(run.cpu.read_psr(), whole.cpu.read_psr());
            CHECK(run.cpu.r == whole.cpu.r);
            CHECK(run.cpu.cr == whole.cpu.cr);
            CHECK(run.cost == whole.cost);
            CHECK(run.entries == whole.entries);
            CHECK(run.returns == whole.returns);
            CHECK(run.raised_at == whole.raised_at);
        }
    }
}

// A reset that a device asks for at its event comes before the next instruction.
TEST(reset_asked_for_at_an_event_comes_before_the_next_instruction) {
    class Watchdog final : public Silent {
       public:
        explicit Watchdog(uint64_t at) : Silent("watchdog", Timing::Timed), at_(at) {
        }

        uint64_t next_event() const override {
            return at_;
        }
        void sync(uint64_t now) override {
            if (now >= at_) {
                at_ = kNever;
                bitten_at = machine_->cpu.cycles;
                machine_->request_reset(1);
            }
        }

        uint64_t bitten_at = 0;

       private:
        uint64_t at_;
    };
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({addi(4, 1), br(2, 0)}, kSup);
        auto watchdog = std::make_shared<Watchdog>(1000);
        b.machine.add(watchdog);
        uint64_t reset_at = 0;
        b.machine.on_reset_request = [&](uint8_t) { reset_at = b.machine.cpu.cycles; };
        b.machine.run_until(2000);
        CHECK(watchdog->bitten_at > 0);
        CHECK_EQ(reset_at, watchdog->bitten_at);
    }
}

// A fast interrupt needs only PSR.FE, and saves to its own registers.
TEST(fast_interrupt) {
    Bench b;
    b.start({br(0, 0)}, psr::kS | psr::kFe);
    auto controller = std::make_shared<OneSource>(41, true);
    b.machine.add(controller);
    b.machine.set_interrupt_controller(controller.get());
    b.run(100);
    controller->set_line(0, true);
    CHECK_EQ(b.run(1000), 41);
    CHECK_EQ(b.machine.cpu.cr[control::kFpc], kCode);
    CHECK_EQ(b.machine.cpu.cr[control::kFpsr], psr::kS | psr::kFe);
    CHECK_EQ(b.psr() & psr::kFe, 0u);
}

// idly4 keeps interrupts off for the instructions after it.
TEST(idly4_holds_an_interrupt_off) {
    Bench b;
    b.start({idly4(), movi(2, 1), movi(3, 1), movi(4, 1), movi(5, 1), movi(6, 1), br(12, 12)}, kSup | psr::kIe);
    auto controller = std::make_shared<OneSource>(40);
    b.machine.add(controller);
    b.machine.set_interrupt_controller(controller.get());
    b.machine.on_pc(kCode + 2, [&](Machine&, uint32_t) { controller->set_line(0, true); });
    CHECK_EQ(b.run(), 40);
    CHECK_EQ(b.epc(), kCode + 10);
    CHECK_EQ(b.r(5), 1u);
}

// ---------------------------------------------------------------------- accesses without a proper answer

TEST(byte_order) {
    Bench b;
    b.put32(0x1800, 0x8182'8384);
    b.start({st(2, 3, 0), sth(2, 3, 6), stb(2, 3, 9), ld(4, 5, 0), ldh(6, 5, 2), ldb(7, 5, 1), br(12, 12)}, kSup);
    b.r(2) = 0x1122'3344;
    b.r(3) = kRam;
    b.r(5) = 0x1800;
    CHECK_EQ(b.run(), kNoException);
    constexpr uint8_t kBytes[] = {0x11, 0x22, 0x33, 0x44, 0, 0, 0x33, 0x44, 0, 0x44};
    for (uint32_t i = 0; i < std::size(kBytes); ++i) {
        CHECK_EQ(b.machine.mem.read(kRam + i, 1), kBytes[i]);
    }
    CHECK_EQ(b.r(4), 0x8182'8384u);
    CHECK_EQ(b.r(6), 0x8384u);
    CHECK_EQ(b.r(7), 0x82u);
    CHECK_EQ(b.machine.mem.bad_accesses.count(), 0u);
}

TEST(access_to_nothing) {
    for (const Engine engine : kEngines) {
        for (const bool store : {false, true}) {
            Bench b(engine);
            b.start({store ? st(2, 3, 0) : ld(2, 3, 0), br(2, 2)}, kSup);
            b.r(2) = 0x1234;
            b.r(3) = kHole;
            CHECK_EQ(b.run(), int(vector::kAccessError));
            CHECK_EQ(b.epc(), kCode);
            CHECK_EQ(b.r(2), 0x1234u);
            CHECK_EQ(b.machine.records().access_fault_count, 1u);
            const BadAccessLog& log = b.machine.mem.bad_accesses;
            CHECK_EQ(log.count(BadAccessKind::Unmapped), 1u);
            CHECK_EQ(log.first().at(0).address, kHole);
            CHECK_EQ(log.first().at(0).pc, kCode);
            CHECK_EQ(log.first().at(0).write, store);
            CHECK(log.first().at(0).reaction == BadAccessReaction::AccessError);
        }
    }
}

// Also of a store that only ends in the flash: then the RAM before it does not change either.
TEST(store_into_the_flash) {
    constexpr uint32_t kFlashBehindRam = kRam + kRamSize;
    for (const Engine engine : kEngines) {
        for (const uint32_t address : {0x400u, kFlashBehindRam - 2}) {
            Bench b(engine);
            b.start({st(2, 3, 0), br(2, 2)}, kSup | psr::kMm);
            b.machine.mem.add_rom(kFlashBehindRam, std::vector<uint8_t>(0x1000, 0xFF), "flash behind");
            b.r(2) = 0xDEAD'BEEF;
            b.r(3) = address;
            const uint32_t before = b.machine.mem.read(address, 4);
            CHECK_EQ(b.run(), int(vector::kAccessError));
            CHECK_EQ(b.machine.mem.read(address, 4), before);
            CHECK_EQ(b.machine.mem.bad_accesses.count(BadAccessKind::RomWrite), 1u);
            CHECK_EQ(b.machine.mem.bad_accesses.count(), 1u);
        }
    }
}

TEST(store_across_two_regions_is_split) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({st(2, 3, 0), ld(4, 3, 0), br(4, 4)}, psr::kS | psr::kMm);
        auto device = std::make_shared<Logging>(0x100);
        b.machine.add(device, {kRam + kRamSize, 0x100});
        b.r(2) = 0x1122'3344;
        b.r(3) = kRam + kRamSize - 2;
        CHECK_EQ(b.run(), kNoException);
        CHECK_EQ(b.r(4), 0x1122'3344u);
        CHECK_EQ(device->log.size(), 4u);
        CHECK_EQ(device->log.at(0).size, 1u);
        CHECK_EQ(device->log.at(0).value, 0x33u);
        CHECK_EQ(b.machine.mem.bad_accesses.count(BadAccessKind::RegionStraddle), 2u);
        CHECK(b.machine.mem.bad_accesses.first().at(0).reaction == BadAccessReaction::Split);
    }
}

TEST(parts_of_a_window) {
    const Placement placement{.base = kDevice, .size = 0x100, .answered = {{0x00, 0x40}}, .supervisor = {{0x10, 0x20}}};
    struct Case {
        uint32_t offset;
        uint32_t psr;
        int exception;
    };
    for (const Engine engine : kEngines) {
        for (const Case& c : {Case{0x08, psr::kEe, kNoException}, Case{0x10, kSup, kNoException},
                              Case{0x10, psr::kEe, int(vector::kAccessError)},
                              Case{0x40, kSup, int(vector::kAccessError)}}) {
            Bench b(engine);
            b.start({st(2, 3, 0), br(2, 2)}, c.psr);
            auto device = std::make_shared<Logging>(0x100);
            b.machine.add(device, placement);
            b.r(3) = kDevice + c.offset;
            CHECK_EQ(b.run(), c.exception);
            CHECK_EQ(device->log.size(), c.exception == kNoException ? 1u : 0u);
        }
    }
}

TEST(bus_error_put_in) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.put(kHandlers + kHandlerSize * vector::kAccessError, {addi(9, 1), rte()});  // and the load again
        b.start({ld(2, 3, 0), br(2, 2)}, kSup);
        b.machine.mem.write(kRam, 4, 77);
        b.machine.add_bus_error({.begin = kRam, .end = kRam + 4, .kinds = access::kRead, .left = 2});
        b.r(3) = kRam;
        b.r(9) = 0;
        CHECK_EQ(b.run(), kNoException);
        CHECK_EQ(b.r(9), 2u);
        CHECK_EQ(b.r(2), 77u);
        CHECK_EQ(b.machine.records().bus_error_count, 2u);
    }
}

TEST(bad_access_log) {
    BadAccessLog log;
    BadAccess scan{BadAccessKind::Unmapped, BadAccessReaction::AccessError, false, 1, 0x1234, kHole, "scan"};
    log.report(scan);
    log.report(scan);
    CHECK_EQ(log.count(), 2u);
    CHECK_EQ(log.sites().size(), 1u);
    for (size_t i = 0; i < 2 * BadAccessLog::kTrackedSites; ++i) {
        ++scan.address;
        log.report(scan);
    }
    CHECK_EQ(log.logged(), 1u);
    CHECK_EQ(log.sites().size(), BadAccessLog::kSitesPerInstruction);
    CHECK_EQ(log.first().size(), BadAccessLog::kKeptFirst);

    // An instruction after all those is still seen, and for each direction.
    BadAccess other = scan;
    other.pc += 2;
    log.report(other);
    CHECK_EQ(log.sites().back().first.pc, other.pc);
    other.write = true;
    log.report(other);
    CHECK_EQ(log.logged(), 3u);
    log.clear();
    CHECK_EQ(log.count(), 0u);
}

// ---------------------------------------------------------------------- the MPU

namespace {

// One with the regions given, as the two words of each, and on.
std::shared_ptr<Mpu> add_mpu(Bench& b, const std::vector<std::pair<uint32_t, uint32_t>>& regions, uint32_t control = 1) {
    auto mpu = std::make_shared<Mpu>();
    b.machine.add(mpu, {Mpu::kBase, Mpu::kSize});
    uint32_t at = Mpu::kBase + 0x200;
    for (const auto& [word0, word1] : regions) {
        b.machine.mem.write(at, 4, word0);
        b.machine.mem.write(at + 4, 4, word1);
        at += 8;
    }
    b.machine.mem.write(Mpu::kBase, 4, control);
    return mpu;
}

constexpr std::pair<uint32_t, uint32_t> kFlashRegion{0x0000'0001, 0x14};  // read and execute
constexpr uint32_t kReadOnly = 0x10;
constexpr uint32_t kReadWrite = 0x18;
constexpr uint32_t k1K = 0x300;
constexpr uint32_t k4K = 0x100;

}  // namespace

TEST(mpu_refuses) {
    struct Case {
        const char* name;
        std::vector<std::pair<uint32_t, uint32_t>> regions;
        uint16_t word;
        int exception;
        uint32_t status;
    };
    constexpr uint32_t kSupervisor = 1u << 12;
    constexpr uint32_t kRead = 1u << 11;
    constexpr uint32_t kWrite = 1u << 10;
    const Case cases[] = {
        {"no region", {kFlashRegion}, ld(2, 3, 0), int(vector::kNoRegionData), kSupervisor | kRead | 1},
        {"permitted", {kFlashRegion, {kRam | 1, kReadWrite}}, st(2, 3, 0), kNoException, 0},
        {"read only", {kFlashRegion, {kRam | 1, kReadOnly}}, st(2, 3, 0), int(vector::kAccessError),
         kSupervisor | kWrite | 2},
        {"two regions", {kFlashRegion, {kRam | 1, kReadWrite}, {kRam | k4K | 1, kReadWrite}}, ld(2, 3, 0),
         int(vector::kAccessError), kSupervisor | kRead | 7},
        {"another 1 KB", {kFlashRegion, {kRam | 0x400 | k1K | 1, kReadWrite}}, ld(2, 3, 0), int(vector::kNoRegionData),
         kSupervisor | kRead | 1},
        {"another domain", {kFlashRegion, {kRam | 3 << 2 | 1, kReadWrite}}, ld(2, 3, 0), int(vector::kNoRegionData),
         kSupervisor | kRead | 1},
    };
    for (const Engine engine : kEngines) {
        for (const Case& c : cases) {
            Bench b(engine);
            b.start({c.word, br(2, 2)}, kSup);
            const auto mpu = add_mpu(b, c.regions);
            b.r(2) = 0x1234;
            b.r(3) = kRam;
            mctest::check(b.run() == c.exception, c.name);
            CHECK_EQ(mpu->status(), c.status);
            CHECK_EQ(b.r(2), 0x1234u);
            CHECK_EQ(b.machine.mem.read(kRam, 4), c.exception == kNoException ? 0x1234u : 0u);
        }
    }
}

TEST(mpu_domain) {
    Bench b;
    b.start({ld(2, 3, 0), br(2, 2)}, kSup);
    add_mpu(b, {kFlashRegion, {kRam | 3 << 2 | 1, kReadWrite}}, 3 << 8 | 1);
    b.r(3) = kRam;
    CHECK_EQ(b.run(), kNoException);
}

// The core's own space is for supervisors only, whatever the regions are.
TEST(mpu_core_space) {
    Bench b;
    b.start({ld(2, 3, 0), br(2, 2)}, psr::kEe);
    const auto mpu = add_mpu(b, {kFlashRegion});
    b.r(3) = Mpu::kBase;
    CHECK_EQ(b.run(), int(vector::kAccessError));
    CHECK_EQ(mpu->status(), 1u << 11 | uint32_t(AccessCause::CoreSpace));
}

// Code that has run before a region is taken away is refused after it.
TEST(mpu_change_reaches_decoded_code) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({jsr(6), st(2, 3, 0), jsr(6), br(6, 6)}, kSup);
        add_mpu(b, {kFlashRegion, {kRam | 1, 0x1C}});
        b.machine.mem.write(kRam, 2, jmp(15));
        b.r(2) = 0;
        b.r(3) = Mpu::kBase + 0x208;
        b.r(6) = kRam;
        CHECK_EQ(b.run(), int(vector::kNoRegionFetch));
        CHECK_EQ(b.epc(), kRam);
    }
}

// Widths below a word set all of the register, and the low byte of what is written is always in bits 7:0.
TEST(mpu_registers) {
    Mpu mpu;
    mpu.write(0x10, 4, 0x1122'3344);
    CHECK_EQ(mpu.read(0x10, 4), 0x1122'3344u);
    CHECK_EQ(mpu.read(0x52, 2), 0x3344u);  // again after 64 bytes
    mpu.write(0x10, 2, 0xABCD);
    CHECK_EQ(mpu.read(0x10, 4), 0xABCD'00CDu);
    mpu.write(0x13, 1, 0x77);
    CHECK_EQ(mpu.read(0x10, 4), 0x77u);

    // The port to the region in the select register
    mpu.write(0x208, 4, kRam | 1);
    mpu.write(0x20C, 4, kReadWrite);
    mpu.write(0x08, 4, 1);
    CHECK_EQ(mpu.read(0x24, 4), kReadWrite | 1);
    CHECK_EQ(mpu.read(0x18, 4), kRam);
    mpu.write(0x24, 4, kReadOnly | 1);
    CHECK_EQ(mpu.regions().size(), 1u);
    CHECK_EQ(mpu.regions()[0].permissions, access::kRead);
}

// ---------------------------------------------------------------------- code

TEST(store_rewrites_code_in_ram) {
    constexpr uint32_t kRoutine = kRam + 0x1000;
    for (const Engine engine : kEngines) {
        Bench b(engine);
        // (misaligned, over the boundary of a page: the code is in the second)
        b.start({jsr(6), st(2, 3, 0), jsr(6), br(6, 6)}, psr::kS | psr::kMm);
        b.machine.mem.write(kRoutine, 2, movi(5, 1));
        b.machine.mem.write(kRoutine + 2, 2, jmp(15));
        b.r(2) = 0xABCDu << 16 | movi(5, 2);
        b.r(3) = kRoutine - 2;
        b.r(6) = kRoutine;
        CHECK_EQ(b.run(), kNoException);
        CHECK_EQ(b.r(5), 2u);
    }
}

TEST(patched_and_stored_flash_is_what_runs) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({movi(5, 1), movi(6, 1), br(4, 0)}, psr::kS);
        b.machine.run_until(1000);
        b.machine.patch_code(kCode, movi(5, 2));
        constexpr uint8_t kBytes[] = {movi(6, 2) >> 8, movi(6, 2) & 0xFF};
        b.machine.store_flash(kCode + 2, kBytes);
        b.machine.run_until(2000);
        CHECK_EQ(b.r(5), 2u);
        CHECK_EQ(b.r(6), 2u);
        CHECK_EQ(b.machine.mem.read(kCode, 2), movi(5, 1));  // (only the code view)
        CHECK_EQ(b.machine.mem.read(kCode + 2, 2), movi(6, 2));
    }
}

TEST(literal_beyond_the_code_view_is_data) {
    constexpr uint32_t kLiteral = kCode + 0x10;
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.put32(kLiteral, 0x1234'5678);
        b.start({lrw(2, 0, 0x10), br(2, 2)}, kSup);
        b.machine.set_code(std::span(b.rom).first(kLiteral));
        int reads = 0;
        b.machine.on_read = [&](uint32_t address, unsigned size, uint32_t) { reads += address == kLiteral && size == 4; };
        CHECK_EQ(b.run(), kNoException);
        CHECK_EQ(b.r(2), 0x1234'5678u);
        CHECK_EQ(reads, 1);
    }
}

TEST(beyond_the_code_view) {
    Bench b;
    b.start({br(0, 0)}, psr::kS);
    Machine& m = b.machine;
    const uint32_t end = m.cfg.code_size;
    CHECK(throws_out_of_range([&] { m.on_pc(end, [](Machine&, uint32_t) {}); }));
    CHECK(throws_out_of_range([&] { m.patch_code(end, 0); }));
    CHECK(throws_out_of_range([&] { m.patch_code(end - 1, 0); }));
    CHECK(!throws_out_of_range([&] { m.patch_code(end - 2, 0x1200); }));
}

// ---------------------------------------------------------------------- snapshots, records, reset

TEST(reset_keeps_the_first_spin) {
    Bench b;
    b.start({br(0, 0)}, psr::kS);
    b.run();
    CHECK(b.machine.spinning());
    const uint64_t at = b.machine.first_spin().at;
    b.machine.reset(0);
    CHECK(!b.machine.spinning());
    CHECK_EQ(b.machine.first_spin().at, at);
    CHECK_EQ(b.machine.first_spin().pc, kCode);
}

TEST(snapshot_has_the_clock_and_the_records) {
    Bench b;
    b.start({bkpt()}, kSup);
    b.machine.set_core_clock(24'000'000);
    b.machine.run_until(100);
    const uint64_t at = b.machine.now();
    const uint64_t spin = b.machine.first_spin().at;
    const Machine::Snapshot snapshot = b.machine.snapshot();
    b.machine.set_core_clock(80'000'000);
    b.machine.reset(0);
    b.machine.run_until(1'000'000);
    b.machine.restore(snapshot);
    CHECK_EQ(b.machine.now(), at);
    CHECK_EQ(b.machine.core_hz(), 24'000'000u);
    CHECK_EQ(b.machine.first_spin().at, spin);
    CHECK_EQ(b.machine.records().exceptions[vector::kBreakpoint], 1u);
}

// From anywhere in it, a run goes on as it did.
TEST(restored_run_goes_on_the_same) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.put(kHandlers + kHandlerSize * 40, {st(7, 6, 0), addi(8, 1), idly4(), rte()});
        b.start({psrclr(kIe), addi(4, 1), st(4, 3, 0), psrset(kIe), ld(5, 3, 0), br(10, 0)}, kSup | psr::kIe);
        auto controller = std::make_shared<OneSource>(40);
        auto flag = std::make_shared<PeriodicFlag>(103, *controller);
        b.machine.add(controller);
        b.machine.set_interrupt_controller(controller.get());
        b.machine.add(flag, {kOther, 0x10});
        b.r(3) = kRam;
        b.r(6) = kOther;
        b.machine.run_until(50);  // before the first: the flag itself is not in a snapshot
        const Machine::Snapshot snapshot = b.machine.snapshot();
        b.machine.run_until(100);
        const CpuState cpu = b.machine.cpu;
        b.machine.restore(snapshot);
        b.machine.run_until(77);
        b.machine.run_until(100);
        CHECK_EQ(b.machine.cpu.cycles, cpu.cycles);
        CHECK_EQ(b.machine.cpu.pc, cpu.pc);
        CHECK(b.machine.cpu.r == cpu.r);
    }
}

// ---------------------------------------------------------------------- debugging

TEST(watched_pc_stops_before_the_instruction) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({movi(2, 1), movi(3, 1), br(4, 0)}, psr::kS);
        b.machine.watch_pc(kCode + 2, true);
        sim::common::Stop stop = b.machine.run_until(10'000);
        CHECK(stop.kind == sim::common::StopKind::Watch);
        CHECK_EQ(stop.pc, kCode + 2);
        CHECK_EQ(b.r(3), 0u);
        b.machine.skip_pc_once(kCode + 2);
        stop = b.machine.run_until(10'000);
        CHECK(stop.kind == sim::common::StopKind::Watch);
        CHECK_EQ(b.r(3), 1u);
        b.machine.watch_pc(kCode + 2, false);
        CHECK(b.machine.run_until(10'000).kind == sim::common::StopKind::Limit);
    }
}

TEST(hook_that_breaks_is_called_once) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({movi(2, 1), movi(3, 1), br(4, 4)}, psr::kS);
        int calls = 0;
        b.machine.on_pc(kCode + 2, [&](Machine& m, uint32_t) {
            ++calls;
            m.request_break();
        });
        CHECK(b.machine.run_until(10'000).kind == sim::common::StopKind::Break);
        CHECK_EQ(b.machine.cpu.pc, kCode + 2);
        CHECK_EQ(b.r(3), 0u);
        CHECK(b.machine.run_until(10'000).kind == sim::common::StopKind::Limit);
        CHECK_EQ(b.r(3), 1u);
        CHECK_EQ(calls, 1);
    }
}

TEST(data_watch_stops_after_the_instruction) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({st(2, 3, 0), movi(4, 1), br(4, 4)}, psr::kS);
        b.r(2) = 0x1122'3344;
        b.r(3) = kRam;
        const int id = b.machine.add_data_watch(
            {.begin = kRam + 3, .end = kRam + 4, .fn = [](uint64_t, uint8_t value, bool) { return value == 0x44; }});
        const sim::common::Stop stop = b.machine.run_until(10'000);
        CHECK(stop.kind == sim::common::StopKind::Break);
        CHECK_EQ(stop.pc, kCode + 2);
        CHECK_EQ(b.machine.mem.read(kRam, 4), 0x1122'3344u);
        CHECK_EQ(b.r(4), 0u);
        b.machine.remove_data_watch(id);
        b.machine.cpu.pc = kCode;
        CHECK(b.machine.run_until(10'000).kind == sim::common::StopKind::Limit);
    }
}

TEST(step_and_exit) {
    Bench b;
    b.start({movi(2, 1), movi(3, 1), br(4, 4)}, psr::kS);
    bool executed = false;
    b.machine.step_instruction(10'000, executed);
    CHECK(executed);
    CHECK_EQ(b.machine.cpu.pc, kCode + 2);
    b.machine.request_exit();
    CHECK(b.machine.run_until(10'000).kind == sim::common::StopKind::Exit);
    CHECK_EQ(b.r(3), 0u);
    b.machine.clear_exit();
    CHECK(b.machine.run_until(10'000).kind == sim::common::StopKind::Limit);
    CHECK_EQ(b.r(3), 1u);
}

// A look at a register that reading changes leaves it as it was.
TEST(peek_changes_nothing) {
    struct Popped final : Silent {
        Popped() : Silent("popped") {
        }
        uint32_t read(uint32_t, unsigned) override {
            return ++value;
        }
        void save(std::vector<uint8_t>& out) const override {
            out.push_back(value);
        }
        void load(const uint8_t*& in) override {
            value = *in++;
        }
        uint8_t value = 4;
    };
    Bench b;
    b.start({br(0, 0)}, psr::kS);
    auto device = std::make_shared<Popped>();
    b.machine.add(device, {kDevice, 0x10});
    uint8_t value = 0;
    CHECK(b.machine.peek(kDevice, value));
    CHECK_EQ(value, 5u);
    CHECK_EQ(device->value, 4u);
    CHECK_EQ(b.machine.peek_register(*device, 0, 1), 5u);
    CHECK_EQ(device->value, 4u);
    CHECK(!b.machine.peek(kHole, value));
    CHECK(b.machine.poke(kRam, 0x5A));
    CHECK_EQ(b.machine.mem.read(kRam, 1), 0x5Au);
    CHECK(!b.machine.poke(0x400, 1));
}

TEST(read_hook_and_snoop) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({ld(2, 3, 0), ld(4, 5, 0), br(4, 4)}, psr::kS);
        b.machine.mem.write(kRam, 4, 0xF0);
        b.r(3) = kRam;
        b.r(5) = kRam + 0x8000;
        b.machine.set_read_hook({kRam >> 10}, [](uint32_t, unsigned, uint32_t& value) { value |= 1; });
        std::vector<std::pair<uint32_t, uint32_t>> seen;
        b.machine.set_snoop([&](uint32_t address, unsigned, uint32_t value) { seen.emplace_back(address, value); },
                            kRam + 0x8000);
        CHECK_EQ(b.run(), kNoException);
        CHECK_EQ(b.r(2), 0xF1u);
        CHECK(seen == (std::vector<std::pair<uint32_t, uint32_t>>{{kRam, 0xF1}}));
    }
}

// The same on every engine: what ran, a call through a register, the accesses that are not to the stack.
TEST(recorder) {
    using Profile = sim::common::Profile;
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.put(0x1100, {jmp(15)});
        b.start({jsr(6), movi(2, 2), st(2, 3, 0), st(2, 0, 0), movi(4, 1), cmpnei(4, 1), bt(12, 4), br(14, 14)}, psr::kS);
        b.r(0) = kRam + 0x100;
        b.r(3) = kRam;
        b.r(6) = 0x1100;
        Recorder recorder;
        b.machine.record(&recorder);
        CHECK_EQ(b.run(), kNoException);
        const Profile profile = recorder.profile();
        CHECK(profile.instructions ==
              (std::vector<Profile::Instruction>{{kCode, 1}, {kCode + 2, 1}, {kCode + 4, 1}, {kCode + 6, 1},
                                                 {kCode + 8, 1}, {kCode + 10, 1}, {kCode + 12, 1, true, 0},
                                                 {kCode + 14, 1}, {0x1100, 1}}));
        CHECK(profile.branches == (std::vector<Profile::Branch>{{Profile::Way::Call, kCode, 0x1100, 1}}));
        CHECK(profile.accesses == (std::vector<Profile::Access>{{kCode + 4, kRam, 4, true, 1}}));
    }
}
