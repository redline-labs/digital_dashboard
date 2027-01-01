// The flash controller: its registers, programs and erases with their times, the locks, the code, and what the program
// sees of a flash that changes.
#include <cmath>
#include <initializer_list>
#include <tuple>
#include <utility>

#include "mctest/test.h"
#include "system_bench.h"

using namespace sim;
using namespace sim::sc560002;
using namespace sim::mcore::encode;
using sim::sc560002::test::kCode;
using sim::sc560002::test::SystemBench;
namespace psr = sim::mcore::psr;

namespace {

constexpr uint32_t kMcr = map::kFlashController;
constexpr uint32_t kLmlr = kMcr + 0x04;
constexpr uint32_t kHlr = kMcr + 0x08;
constexpr uint32_t kSlmlr = kMcr + 0x0C;
constexpr uint32_t kLmsr = kMcr + 0x10;
constexpr uint32_t kHsr = kMcr + 0x14;
constexpr uint32_t kAr = kMcr + 0x18;
constexpr uint32_t kBiucr = kMcr + 0x1C;
constexpr uint32_t kBiuapr = kMcr + 0x20;

constexpr uint32_t kEhv = 1u << 0;
constexpr uint32_t kErs = 1u << 2;
constexpr uint32_t kPgm = 1u << 4;
constexpr uint32_t kStop = 1u << 6;
constexpr uint32_t kPeg = 1u << 9;
constexpr uint32_t kDone = 1u << 10;
constexpr uint32_t kEer = 1u << 15;
constexpr uint32_t kMcrAfterReset = 0x05303600;
constexpr uint32_t kPassed = kDone | kPeg;

constexpr uint64_t kErased = ~uint64_t{0};
constexpr uint32_t kLowLockedButNone = 0x001FFFFF;

constexpr mcore::Engine kEngines[] = {mcore::Engine::Interpreter, mcore::Engine::Block, mcore::Engine::Jit};

struct FlashBench : SystemBench {
    using SystemBench::SystemBench;

    uint32_t mcr() {
        return read(kMcr);
    }
    void set(uint32_t bits) {
        write(kMcr, mcr() | bits);
    }
    void clear(uint32_t bits) {
        write(kMcr, mcr() & ~bits);
    }
    // as the program makes it
    void store(uint32_t address, uint32_t value, unsigned size = 4) {
        machine.write(address, size, value, map::kRam);
    }
    void advance(double seconds) {
        machine.set_time(machine.now() + uint64_t(std::llround(seconds * double(machine.cfg.tick_hz))));
    }

    void unlock(uint32_t low_mid = 0, uint32_t high = 0) {
        write(kLmlr, 0xA1A11111);
        write(kSlmlr, 0xC3C33333);
        write(kHlr, 0xB2B22222);
        write(kLmlr, low_mid);
        write(kSlmlr, low_mid);
        write(kHlr, high);
    }

    // What MCR reads when the longest program is over.
    uint32_t program(uint32_t address, uint64_t value) {
        set(kPgm);
        store(address, uint32_t(value >> 32));
        store(address + 4, uint32_t(value));
        set(kEhv);
        advance(FlashController::kFailedProgramSeconds);
        const uint32_t status = mcr();
        clear(kEhv);
        clear(kPgm);
        return status & kPassed;
    }
    void start_erase(uint32_t low_mid, uint32_t high) {
        set(kErs);
        write(kLmsr, low_mid);
        write(kHsr, high);
        store(0, 0);
        set(kEhv);
    }
    uint32_t erase(uint32_t low_mid, uint32_t high, double seconds) {
        start_erase(low_mid, high);
        advance(seconds);
        const uint32_t status = mcr();
        clear(kEhv);
        clear(kErs);
        return status & kPassed;
    }
    // What a data access and a fetch get.
    bool holds(uint32_t address, uint32_t word) {
        return read(address) == word && mcore::load_be32(&machine.code()[address]) == word;
    }
};

constexpr double kSmallErase = FlashController::kSmallBlockEraseSeconds;
constexpr double kLargeErase = FlashController::kLargeBlockEraseSeconds;

uint64_t without_bits(std::initializer_list<unsigned> bits) {
    uint64_t value = kErased;
    for (const unsigned bit : bits) {
        value &= ~(uint64_t{1} << bit);
    }
    return value;
}

}  // namespace

// ---------------------------------------------------------------------- registers

TEST(after_a_reset) {
    FlashBench b;
    CHECK_EQ(b.mcr(), kMcrAfterReset);
    CHECK_EQ(b.read(kLmlr), 0x001FFFFFu);
    CHECK_EQ(b.read(kSlmlr), 0x001FFFFFu);
    CHECK_EQ(b.read(kHlr), 0x0FFFFFFFu);
    CHECK_EQ(b.read(kLmsr), 0u);
    CHECK_EQ(b.read(kHsr), 0u);
    CHECK_EQ(b.read(kAr), 0u);
    CHECK_EQ(b.read(kBiucr), 0xFF00u);
    CHECK_EQ(b.read(kBiuapr), 0xFFFF'FFFFu);
    b.flash->ecc_event();
    CHECK_EQ(b.mcr(), kMcrAfterReset | kEer);
    b.write(kMcr + 3, 0x80, 1);  // not EER's byte
    CHECK_EQ(b.mcr(), kMcrAfterReset | kEer);
    b.write(kMcr, kEer);  // and every control bit 0, as it was
    CHECK_EQ(b.mcr(), kMcrAfterReset);
    CHECK_EQ(b.bad(), 0u);
}

TEST(registers_take_their_password_and_their_bits) {
    FlashBench b;
    b.write(kLmlr, 0);
    CHECK_EQ(b.read(kLmlr), 0x001FFFFFu);  // no password yet
    b.write(kLmlr, 0xA1A11111);
    CHECK_EQ(b.read(kLmlr), 0x801FFFFFu);
    b.write(kLmlr, 0);
    CHECK_EQ(b.read(kLmlr), 0x800C0000u);  // the two mid blocks that do not exist stay locked
    b.write(kLmlr + 3, 0x12, 1);
    CHECK_EQ(b.read(kLmlr), 0x800C0012u);
    b.write(kHlr, 0xB2B22222);
    b.write(kHlr, 0x0000005A);
    CHECK_EQ(b.read(kHlr), 0x8FFFFF5Au);
    b.write(kSlmlr, 0xA1A11111);  // another register's
    CHECK_EQ(b.read(kSlmlr), 0x001FFFFFu);

    b.write(kLmsr, 0xFFFF'FFFF);
    CHECK_EQ(b.read(kLmsr), 0x0003FFFFu);
    b.write(kHsr, 0xFFFF'FFFF);
    CHECK_EQ(b.read(kHsr), 0xFFu);
    b.write(kAr, 0x1234);
    CHECK_EQ(b.read(kAr), 0u);
    b.write(kBiucr, 0x1234'5678);
    CHECK_EQ(b.read(kBiucr), 0x1234'5678u);
    b.write(kBiuapr, 0);
    CHECK_EQ(b.read(kBiuapr), 0xFFFF'FC00u);
    CHECK_EQ(b.bad(), 0u);
    b.flash->reset();
    CHECK_EQ(b.read(kLmsr), 0u);
    CHECK_EQ(b.read(kHsr), 0u);

    CHECK_EQ(b.read(kMcr + 0x24), 0u);
    b.write(kMcr + 0x24, 1);
    CHECK_EQ(b.bad(mcore::BadAccessKind::BeyondRegisters), 2u);
}

// A write that changes more than one control bit changes the first in the manual's order.
TEST(control_bits) {
    FlashBench b;
    b.unlock();
    b.set(kErs | kPgm);
    CHECK_EQ(b.mcr() & (kErs | kPgm), kErs);
    b.set(kPgm);  // not with ERS set
    CHECK_EQ(b.mcr() & kPgm, 0u);
    b.set(kStop);  // nor this
    CHECK_EQ(b.mcr() & kStop, 0u);
    b.set(kEhv);  // no store yet
    CHECK_EQ(b.mcr() & (kEhv | kDone), kDone);
    CHECK_EQ(b.flash->counts().problems, 3u);

    b.write(kLmsr, 1u << 8);
    b.store(0x20000, 0);
    b.write(kLmsr, 1u << 9);  // the selection is fixed by then
    CHECK_EQ(b.read(kLmsr), 1u << 8);
    b.store(0x20000, 0);  // one store is enough
    b.set(kEhv);
    CHECK_EQ(b.mcr() & (kEhv | kDone), kEhv);
    b.clear(kErs);  // not while it runs
    CHECK_EQ(b.mcr() & kErs, kErs);
    b.store(0x20000, 0);
    CHECK_EQ(b.flash->counts().problems, 7u);
    b.advance(kSmallErase);
    b.clear(kErs);  // nor before EHV is
    CHECK_EQ(b.mcr() & (kErs | kDone), kErs | kDone);
    b.clear(kEhv);
    b.clear(kErs);
    CHECK_EQ(b.mcr(), kMcrAfterReset);

    b.set(kStop | kPgm);
    CHECK_EQ(b.mcr() & (kStop | kPgm), kStop);
    b.set(kPgm);
    CHECK_EQ(b.mcr() & kPgm, 0u);
    b.clear(kStop);
    CHECK_EQ(b.mcr(), kMcrAfterReset);
    CHECK_EQ(b.flash->counts().problems, 9u);

    for (const uint32_t operation : {kPgm, kErs}) {  // a store counts only for the operation it was made in
        b.set(operation);
        b.store(0x20000, 0);
        b.clear(operation);
        b.set(operation);
        b.set(kEhv);
        CHECK_EQ(b.mcr() & (kEhv | kDone), kDone);
        b.clear(operation);
    }
    CHECK_EQ(b.flash->counts().problems, 11u);

    b.set(kPgm);
    b.store(0x20000, 0);
    b.set(kEhv);
    b.advance(1e-3);
    b.clear(kPgm);
    CHECK_EQ(b.mcr() & (kPgm | kDone), kPgm | kDone);
    CHECK_EQ(b.flash->counts().problems, 12u);
}

// ---------------------------------------------------------------------- programming

TEST(stores_outside_a_sequence_are_refused) {
    for (const mcore::Engine engine : kEngines) {
        FlashBench b(engine, {{kCode, {st(2, 3, 0), br(2, 2)}}});
        b.machine.cpu.r[2] = 0x1234'5678;
        b.machine.cpu.r[3] = 0x40000;
        b.run_ticks(10'000);
        CHECK(b.holds(0x40000, 0xFFFF'FFFF));
        CHECK_EQ(b.machine.records().access_fault_count, 1u);
        CHECK_EQ(b.bad(mcore::BadAccessKind::RomWrite), 1u);

        b.unlock();
        b.set(kPgm);
        b.machine.set_pc(kCode);
        b.run_ticks(10'000);
        CHECK_EQ(b.machine.records().access_fault_count, 1u);
        b.set(kEhv);
        b.advance(20e-6);
        CHECK_EQ(b.mcr() & kPassed, kPassed);
        CHECK(b.holds(0x40000, 0x1234'5678));
    }
}

TEST(program_changes_the_bytes_when_it_is_done) {
    FlashBench b;
    b.unlock();
    b.set(kPgm);
    b.store(0x40008, 0x1234'5678);
    b.store(0x4000C, 0x9ABC'DEF0);
    b.set(kEhv);
    const double duration = FlashController::program_seconds(4, false);
    b.advance(duration * 0.9);
    CHECK_EQ(b.mcr() & kDone, 0u);
    CHECK(b.holds(0x40008, 0xFFFF'FFFF));
    CHECK(!b.flash->array_changed());
    b.advance(duration * 0.2);
    CHECK_EQ(b.mcr() & kPassed, kPassed);
    CHECK(b.holds(0x40008, 0x1234'5678));
    CHECK(b.holds(0x4000C, 0x9ABC'DEF0));
    CHECK(b.flash->array_changed());
    CHECK_EQ(b.flash->counts().programs, 1u);
    CHECK(std::abs(b.flash->counts().program_seconds - duration) < 1e-12);

    // With PGM still set, EHV cleared lets the next store begin another page.
    b.clear(kEhv);
    b.store(0x40020, 0);
    b.set(kEhv);
    b.advance(1e-3);
    CHECK_EQ(b.mcr() & kPassed, kPassed);
    CHECK(b.holds(0x40020, 0));
    b.clear(kEhv);
    b.clear(kPgm);
    CHECK_EQ(b.flash->counts().problems, 0u);
}

TEST(stores_that_a_program_drops) {
    FlashBench b;
    b.unlock();
    b.set(kPgm);
    b.store(0x40000, 0x12, 1);
    b.store(0x40002, 0x1234, 2);
    b.store(0x40004, 0x1111'1111);
    b.store(0x40004, 0x2222'2222);  // the last one counts
    b.store(0x40020, 0);            // another page
    b.set(kEhv);
    b.store(0x40008, 0);
    b.advance(1e-3);
    CHECK_EQ(b.mcr() & kPassed, kPassed);
    CHECK(b.holds(0x40000, 0xFFFF'FFFF));
    CHECK(b.holds(0x40004, 0x2222'2222));
    CHECK(b.holds(0x40008, 0xFFFF'FFFF));
    CHECK(b.holds(0x40020, 0xFFFF'FFFF));
    CHECK_EQ(b.flash->counts().problems, 4u);
}

// Programming clears bits only. One that asks for a 1 where there is a 0 fails, with AR at its page.
TEST(program_over_programmed_bits_fails) {
    FlashBench b;
    b.unlock();
    CHECK_EQ(b.program(0x40030, 0xF0F0'F0F0'FFFF'FFFF), kPassed);
    CHECK_EQ(b.program(0x40030, 0x0FFF'FFFF'FFFF'FFFF), kDone);
    CHECK(b.holds(0x40030, 0x00F0'F0F0));
    CHECK_EQ(b.read(kAr), 0x40020u);
    CHECK_EQ(b.flash->counts().programs, 2u);
    CHECK_EQ(b.flash->counts().failures, 1u);
    CHECK_EQ(b.flash->counts().problems, 0u);

    b.set(kPgm);
    b.flash->array_write(FlashController::kArraySize + 0x44, 4, 0);  // nor is there a page past the array
    b.set(kEhv);
    b.advance(1e-3);
    CHECK_EQ(b.mcr() & kPassed, kDone);
    CHECK_EQ(b.read(kAr), FlashController::kArraySize + 0x40);
    CHECK_EQ(b.flash->counts().problems, 1u);
}

// As a unit has it: the ones of which everything was locked but one low block.
TEST(locked_block_is_left_alone_and_said_to_have_worked) {
    FlashBench b;
    b.set(kPgm);
    b.store(0x80000, 0);
    b.set(kEhv);
    CHECK_EQ(b.mcr() & kPassed, kPassed);  // at once
    b.clear(kEhv);
    b.clear(kPgm);
    CHECK_EQ(b.read(kAr), 0u);
    CHECK(b.holds(0x80000, 0xFFFF'FFFF));
    CHECK_EQ(b.flash->counts().locked, 1u);
    CHECK_EQ(b.flash->counts().programs, 0u);
    CHECK_EQ(b.flash->counts().failures, 0u);
    CHECK_EQ(b.flash->counts().problems, 1u);

    for (const auto& [open, locked, block] : {std::tuple{0x10000u, 0x2C000u, 4}, std::tuple{0x2C100u, 0x10100u, 11}}) {
        b.unlock(kLowLockedButNone & ~(1u << block), 0xFF);
        CHECK_EQ(b.program(open, 0x1234'5678'5AA5'C33C), kPassed);
        CHECK_EQ(b.program(locked, 0x1234'5678'5AA5'C33C), kPassed);
        CHECK(b.holds(open, 0x1234'5678));
        CHECK(b.holds(locked, 0xFFFF'FFFF));
    }
    CHECK_EQ(b.flash->counts().locked, 3u);

    // Either of the two sets of low and mid locks is enough.
    b.unlock();
    b.write(kSlmlr, 1u << 17);
    b.program(0x60000, 0);
    CHECK(b.holds(0x60000, 0xFFFF'FFFF));
    b.program(0x40000, 0);
    CHECK(b.holds(0x40000, 0));
}

TEST(high_lock_bit_n_is_of_high_block_n) {
    FlashBench b;
    b.unlock(kLowLockedButNone, 0x7F);
    CHECK_EQ(b.program(0x17FFE0, 0x1234'5678'EDCB'A987), kPassed);
    CHECK(b.holds(0x17FFE0, 0x1234'5678));
    CHECK(b.holds(0x17FFE4, 0xEDCB'A987));
    CHECK_EQ(b.program(0x80000, 0), kPassed);
    CHECK(b.holds(0x80000, 0xFFFF'FFFF));
    CHECK_EQ(b.flash->counts().locked, 1u);
}

// ---------------------------------------------------------------------- times

// Which of a unit's doublewords took how many pulses.
TEST(pulses) {
    for (unsigned bit = 0; bit < 64; bit++) {
        const bool two = bit <= 14 || bit == 30 || bit >= 48;
        CHECK_EQ(FlashController::program_pulses(kErased, without_bits({bit})), two ? 2u : 3u);
    }
    CHECK_EQ(FlashController::program_pulses(kErased, 0x00FF'FFFF'FFFF'FFFF), 1u);
    CHECK_EQ(FlashController::program_pulses(kErased, without_bits({50, 51})), 1u);
    CHECK_EQ(FlashController::program_pulses(kErased, without_bits({14, 15})), 2u);
    CHECK_EQ(FlashController::program_pulses(kErased, without_bits({0, 9})), 2u);
    CHECK_EQ(FlashController::program_pulses(kErased, without_bits({0, 14})), 3u);
    CHECK_EQ(FlashController::program_pulses(kErased, without_bits({14, 32})), 4u);
    CHECK_EQ(FlashController::program_pulses(kErased, 0x1234'5678'9ABC'DEF0), 4u);
    CHECK_EQ(FlashController::program_pulses(kErased, kErased), 0u);
    CHECK_EQ(FlashController::check_bits(kErased), 0xFFu);
}

// The unit's times from EHV to DONE. They include 0.5 us of the routine that measured them, and its poll came up to
// 0.34 us late.
TEST(program_times) {
    constexpr uint32_t kLow = 0x10000;
    constexpr uint32_t kHigh = 0x160000;
    const std::vector<uint32_t> one = {0x4100'0001, 0xBEFF'FFFE};
    const std::vector<uint32_t> four = {0x4300'0000, 0xBCFF'FFFF, 0x4300'0000, 0xBCFF'FFFF,
                                        0x4300'0000, 0xBCFF'FFFF, 0x4300'0000, 0xBCFF'FFFF};
    const std::vector<uint32_t> half = {0, 0xFFFF'FFFF, 0, 0xFFFF'FFFF, 0, 0xFFFF'FFFF, 0, 0xFFFF'FFFF};
    struct Case {
        uint32_t page;
        std::vector<uint32_t> words;
        double unit_us;
    };
    const std::vector<Case> cases = {
        {kLow, one, 8.82},
        {kHigh, one, 9.84},
        {kLow + 0x20, four, 20.30},
        {kHigh + 0x20, four, 21.30},
        {kLow + 0x40, half, 12.54},
        {kHigh + 0x40, half, 13.60},
        {kLow + 0x60, {0x00FF'FFFF, 0xFFFF'FFFF}, 5.79},
        {kLow + 0x80, {0xFFFF'FFFF, 0xFFFF'7FFF}, 7.81},
        {kLow + 0xA0, {0xFFFF'FFFF, 0xFFFF'FFFF}, 1.40},
        {kLow + 0x40, {0, 0xFFFF'FFFF}, 1.40},  // a second time: nothing left to program
    };
    FlashBench b;
    b.unlock();
    for (const Case& c : cases) {
        b.set(kPgm);
        for (size_t i = 0; i < c.words.size(); i++) {
            b.store(c.page + 4 * uint32_t(i), c.words[i]);
        }
        b.set(kEhv);
        const double us = double(b.flash->next_event() - b.machine.now()) / double(b.machine.cfg.tick_hz) * 1e6 + 0.5;
        mctest::check(us <= c.unit_us + 0.1 && us >= c.unit_us - 0.45, "the time of a program at " +
                                                                           std::to_string(c.page) + ": " +
                                                                           std::to_string(us));
        b.advance(1e-3);
        b.clear(kEhv);
        b.clear(kPgm);
    }
    CHECK_EQ(b.flash->counts().failures, 0u);

    b.set(kPgm);
    b.store(kLow, 0xFFFF'FFFF);
    b.set(kEhv);
    b.advance(FlashController::kFailedProgramSeconds - 1e-6);
    CHECK_EQ(b.mcr() & kDone, 0u);
    b.advance(2e-6);
    CHECK_EQ(b.mcr() & kPassed, kDone);
}

// Measured: 160.8 to 163.1 ms and 226.3 to 240.5 ms for one block, 325.6 and 472.7 ms for two.
TEST(erase_times_add_up) {
    FlashBench b;
    b.unlock();
    const auto done_between = [&b](uint32_t low_mid, uint32_t high, double from, double to) {
        b.start_erase(low_mid, high);
        b.advance(from);
        const bool early = (b.mcr() & kDone) != 0;
        b.advance(to - from);
        const bool done = (b.mcr() & kPassed) == kPassed;
        b.clear(kEhv);
        b.clear(kErs);
        return !early && done;
    };
    CHECK(done_between(1u << 4, 0, 0.1608, 0.1631));
    CHECK(done_between(1u << 16, 0, 0.2263, 0.2405));
    CHECK(done_between(0, 1u << 7, 0.2263, 0.2405));
    CHECK(done_between(1u << 4 | 1u << 11, 0, 0.3230, 0.3260));
    CHECK(done_between(0, 1u << 4 | 1u << 5, 0.4700, 0.4730));
    CHECK(std::abs(b.flash->counts().erase_seconds - (3 * kSmallErase + 4 * kLargeErase)) < 1e-9);
}

// ---------------------------------------------------------------------- erasing

TEST(erase_clears_the_selected_blocks_alone) {
    std::vector<std::pair<uint32_t, std::vector<uint16_t>>> zeros;
    for (const uint32_t address : {0x1FFFEu, 0x20000u, 0x23FFEu, 0x24000u, 0x80000u, 0xA0000u}) {
        zeros.push_back({address, {0}});
    }
    FlashBench b(mcore::Engine::Block, zeros);
    b.unlock(1);
    std::vector<std::pair<uint32_t, uint32_t>> erased;
    b.flash->on_erased = [&erased](uint32_t base, uint32_t size) { erased.emplace_back(base, size); };
    b.start_erase(1u << 8, 1);
    b.advance((kSmallErase + kLargeErase) * 0.99);
    CHECK_EQ(b.read(0x20000, 2), 0u);
    CHECK_EQ(b.mcr() & kDone, 0u);
    b.advance((kSmallErase + kLargeErase) * 0.02);
    CHECK_EQ(b.mcr() & kPassed, kPassed);
    b.clear(kEhv);
    b.clear(kErs);
    for (const auto& [address, value] : {std::pair{0x1FFFEu, 0u}, std::pair{0x20000u, 0xFFFFu},
                                         std::pair{0x23FFEu, 0xFFFFu}, std::pair{0x24000u, 0u},
                                         std::pair{0x80000u, 0xFFFFu}, std::pair{0xA0000u, 0u}}) {
        CHECK_EQ(b.read(address, 2), value);
    }
    CHECK(erased == (std::vector<std::pair<uint32_t, uint32_t>>{{0x20000, 0x4000}, {0x80000, 0x20000}}));
    CHECK_EQ(b.flash->counts().blocks_erased, 2u);
    CHECK_EQ(b.flash->counts().problems, 0u);

    CHECK_EQ(b.erase(0, 1u << 1, kLargeErase * 1.01), kPassed);
    CHECK_EQ(b.read(0xA0000, 2), 0xFFFFu);
    CHECK(erased.back() == std::pair(0xA0000u, 0x20000u));

    // A locked block takes no time.
    CHECK_EQ(b.erase(1, 0, 0), kPassed);
    CHECK_EQ(b.flash->counts().locked, 1u);
    CHECK_EQ(b.erase(1 | 1u << 9, 0, kSmallErase * 1.01), kPassed);
    CHECK_EQ(b.read(0x24000, 2), 0xFFFFu);
    CHECK_EQ(b.flash->counts().locked, 2u);
    CHECK_EQ(b.read(0), uint32_t{sc560002::test::kHandler});

    CHECK_EQ(b.erase(0, 0, 0), kPassed);  // nothing selected
    CHECK_EQ(b.flash->counts().erases, 5u);
    CHECK_EQ(b.flash->counts().problems, 3u);
}

TEST(abort_and_reset_leave_the_bytes) {
    FlashBench b(mcore::Engine::Block, {{0x20000, {0}}});
    b.unlock();
    b.start_erase(1u << 8, 0);
    b.advance(0.1);
    b.clear(kEhv);
    CHECK_EQ(b.mcr() & kPassed, kDone);
    b.advance(0.1);
    CHECK_EQ(b.read(0x20000, 2), 0u);
    b.clear(kErs);

    b.set(kPgm);
    b.store(0x20008, 0);
    b.set(kEhv);
    b.flash->reset();
    b.advance(1e-3);
    CHECK_EQ(b.mcr(), kMcrAfterReset);
    CHECK(b.holds(0x20008, 0xFFFF'FFFF));
    CHECK_EQ(b.flash->counts().failures, 2u);
}

// ---------------------------------------------------------------------- the code

// Three doublewords as a unit read them, each programmed a second time.
TEST(doubleword_programmed_twice) {
    using Read = FlashController::EccRead;
    FlashBench b;
    b.unlock();
    const auto twice = [&b](uint32_t address, uint64_t first, uint64_t second) {
        CHECK_EQ(b.program(address, first), kPassed);
        CHECK_EQ(b.program(address, second), kDone);
        uint64_t value = 0;
        const Read read = b.flash->ecc_read(address, value);
        return std::pair{read, value};
    };
    const auto flagged = twice(0x2C000, without_bits({36}), without_bits({9}));
    CHECK(flagged == std::pair(Read::Uncorrectable, without_bits({36, 9})));
    const auto check_bit = twice(0x2C008, without_bits({50}), without_bits({8}));
    CHECK(check_bit == std::pair(Read::Corrected, without_bits({50, 8})));
    const auto data_bit = twice(0x2C010, without_bits({36}), without_bits({18}));
    CHECK(data_bit == std::pair(Read::Corrected, without_bits({36})));  // bit 18 reads 1 again
    CHECK(b.holds(0x2C014, 0xFFFB'FFFF));                              // and is 0 in the array
    const auto one_bit = twice(0x2C018, without_bits({12}), without_bits({0}));
    CHECK(one_bit == std::pair(Read::Corrected, without_bits({12, 0, 49})));  // a wrong correction: bit 49 is a 1
    // The first test word of a unit, made the same way
    CHECK(twice(0x2C020, without_bits({32}), without_bits({31})).first == Read::Uncorrectable);

    uint64_t value = 0;
    b.program(0x2C040, 0x1234'5678'9ABC'DEF0);
    CHECK(b.flash->ecc_read(0x2C047, value) == Read::Clean);
    CHECK_EQ(value, 0x1234'5678'9ABC'DEF0u);

    CHECK_EQ(b.flash->stale_doublewords(), 5u);
    const auto kept = b.flash->stale_checks();
    b.erase(1u << 11, 0, kSmallErase);
    CHECK_EQ(b.flash->stale_doublewords(), 0u);
    CHECK(b.flash->ecc_read(0x2C000, value) == Read::Clean);
    CHECK_EQ(value, kErased);
    b.flash->set_stale_checks(kept);
    CHECK(b.flash->ecc_read(0x2C000, value) == Read::Uncorrectable);
}

// ---------------------------------------------------------------------- what the machine keeps of it

TEST(snapshot_has_the_array_once_it_has_changed) {
    FlashBench b;
    b.unlock();
    const auto before = b.machine.snapshot();
    CHECK_EQ(b.program(0x40000, without_bits({36})), kPassed);
    CHECK_EQ(b.program(0x40000, without_bits({9})), kDone);
    b.set(kPgm);
    b.store(0x40028, 0x1122'3344);
    b.set(kEhv);
    const auto during = b.machine.snapshot();
    b.advance(1e-3);
    CHECK_EQ(b.mcr() & kPassed, kPassed);
    CHECK(b.holds(0x40028, 0x1122'3344));

    b.machine.restore(before);
    CHECK(b.holds(0x40000, 0xFFFF'FFFF));
    CHECK(b.holds(0x40028, 0xFFFF'FFFF));
    CHECK(!b.flash->array_changed());
    CHECK_EQ(b.flash->stale_doublewords(), 0u);
    CHECK_EQ(b.flash->counts().programs, 0u);

    b.machine.restore(during);  // the program goes on
    CHECK(b.holds(0x40000, 0xFFFF'FFEF));
    CHECK_EQ(b.flash->stale_doublewords(), 1u);
    CHECK_EQ(b.mcr() & kDone, 0u);
    b.advance(1e-3);
    CHECK_EQ(b.mcr() & kPassed, kPassed);
    CHECK(b.holds(0x40028, 0x1122'3344));

    FlashBench other;  // that has never changed its own
    other.machine.restore(during);
    CHECK(other.holds(0x40000, 0xFFFF'FFEF));
    other.machine.restore(before);
    CHECK(other.holds(0x40000, 0xFFFF'FFFF));
}

// Code that is erased and programmed anew is what runs then, a literal included, and a snapshot runs the code of its
// own time.
TEST(program_that_is_programmed_anew) {
    constexpr uint32_t kLiteral = kCode + 0x10;
    for (const mcore::Engine engine : kEngines) {
        FlashBench b(engine, {{kCode, {lrw(2, kCode, kLiteral), br(2, 2)}}, {kLiteral, {0x1111, 0x1111}}});
        const auto run = [&b] {
            b.machine.cpu.r[2] = 0;
            b.machine.cpu.r[3] = 0;
            b.machine.set_pc(kCode);
            b.run_ticks(10'000);
            return std::pair{b.machine.cpu.r[2], b.machine.cpu.r[3]};
        };
        const std::pair old_result{0x1111'1111u, 0u};
        const std::pair new_result{0x2222'2222u, 7u};
        CHECK(run() == old_result);
        const auto before = b.machine.snapshot();

        b.unlock();
        CHECK_EQ(b.erase(1u << 1, 0, kSmallErase), kPassed);
        const auto code = uint64_t{lrw(2, kCode, kLiteral)} << 48 | uint64_t{movi(3, 7)} << 32 |
                          uint64_t{br(4, 4)} << 16 | 0xFFFF;
        CHECK_EQ(b.program(kCode, code), kPassed);
        CHECK_EQ(b.program(kLiteral, 0x2222'2222'FFFF'FFFF), kPassed);
        CHECK(run() == new_result);
        const auto after = b.machine.snapshot();

        b.machine.restore(before);
        CHECK(run() == old_result);
        b.machine.restore(after);
        CHECK(run() == new_result);
        CHECK_EQ(b.machine.records().access_fault_count, 0u);
    }
}
