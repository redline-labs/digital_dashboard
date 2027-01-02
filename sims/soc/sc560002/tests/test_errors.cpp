// The error logic: the flags and the error output, the injection, the flash's test words, defects, upsets, the MISR.
#include <array>
#include <map>
#include <string>
#include <utility>

#include "mcore/cache.h"
#include "mctest/test.h"
#include "system_bench.h"

using namespace sim;
using namespace sim::sc560002;
using namespace sim::mcore::encode;
using sim::sc560002::test::kCode;
using sim::sc560002::test::SystemBench;

namespace {

constexpr uint32_t kFlagsF5 = map::kErrorFlagsF5;
constexpr uint32_t kFlagsD5 = map::kErrorFlagsD5;
constexpr uint32_t kMaskLow = kFlagsF5 + 0x104;
constexpr uint32_t kMaskHigh = kFlagsD5 + 0x108;
constexpr uint32_t kProbe = map::kErrorInjection + 0x0C;
constexpr uint32_t kMcr = map::kFlashController;
constexpr uint32_t kMcrAfterReset = 0x05303600;
constexpr uint32_t kEer = 1u << 15;
constexpr uint32_t kCacheControl = mcore::CacheController::kBase;
constexpr uint32_t kData = map::kRam + 0x100;

struct ErrorBench : SystemBench {
    using SystemBench::SystemBench;

    bool flags_are(uint32_t in_f5, uint32_t in_d5) {
        return read(kFlagsF5) == in_f5 && read(kFlagsD5) == in_d5;
    }
    bool eer() const {
        return (flash->mcr() & kEer) != 0;
    }
    void clear() {
        write(kFlagsF5, 7);
        write(kFlagsD5, 7);
        write(kMcr, kEer);
    }
};

common::FaultRecord upset(const std::string& effect, uint32_t value, std::map<std::string, double> args,
                          const common::Activation& when) {
    common::FaultRecord record = test::fault("soc.ram", effect, when);
    record.effect.bits = value;
    record.effect.args = std::move(args);
    return record;
}

}  // namespace

// ---------------------------------------------------------------------- flags

TEST(flags_clear_by_ones_in_the_bytes_written) {
    ErrorBench b;
    b.errors->flags = {~0u, ~0u};
    b.write(kFlagsF5 + 2, 0x00F0, 2);
    CHECK_EQ(b.errors->flags[0], 0xFFFF'FF0Fu);
    b.write(kFlagsF5 + 1, 0x01, 1);
    CHECK_EQ(b.errors->flags[0], 0xFFFE'FF0Fu);
    CHECK_EQ(b.errors->flags[1], ~0u);
    CHECK_EQ(b.read(kFlagsF5 + 2, 2), 0xFF0Fu);
}

// What answers of the two pages. F5 has five words more, of which the first is not 0.
TEST(rest_of_the_pages_is_a_transfer_error) {
    ErrorBench b;
    CHECK_EQ(b.read(kFlagsF5 + 0x200), 0x1000u);
    CHECK_EQ(b.read(kFlagsF5 + 0x210), 0u);
    b.write(kFlagsF5 + 0x210, 0x1234);
    CHECK_EQ(b.read(kFlagsF5 + 0x210), 0x1234u);
    b.write(kFlagsF5 + 0x200, 0);
    b.machine.reset(0);
    CHECK_EQ(b.read(kFlagsF5 + 0x200), 0x1000u);
    for (const uint32_t address :
         {kFlagsF5 + 4, kFlagsF5 + 0x100, kFlagsF5 + 0x108, kFlagsF5 + 0x214, kFlagsF5 + 0x8000, kFlagsD5 + 4,
          kFlagsD5 + 0x104, kFlagsD5 + 0x10C, kFlagsD5 + 0x20C}) {
        CHECK(b.machine.mem.reach(address, 4, false) == mcore::MemoryMap::Reach::Unmapped);
    }
}

TEST(error_output_is_the_flags_of_d5) {
    ErrState errors;
    CHECK(errors.raise_in(ErrState::kModuleF5, ErrState::kUncorrectable));
    CHECK(!errors.error_out());
    CHECK(errors.raise(ErrState::kUncorrectable));
    CHECK(errors.error_out());
    CHECK(!errors.raise(ErrState::kUncorrectable));
}

TEST(reset_clears_flags_and_mask) {
    ErrorBench b;
    b.write(kMaskLow, 0x1234);
    b.write(kMaskHigh, 0x5678);
    b.read(kProbe);
    b.errors->raise(ErrState::kCorrected);
    b.f5->on_change();
    CHECK(b.error_line->level());
    b.machine.reset(0);
    CHECK(!b.error_line->level());
    CHECK(b.flags_are(0, 0));
    CHECK_EQ(b.read(kMaskLow), 0u);
    CHECK_EQ(b.read(kMaskHigh), 0u);
    b.write(kMaskLow, 0);  // (the value that the read gave before the reset is gone too)
    CHECK(b.flags_are(0, 0));
    b.machine.reset(0);
    b.write(kMaskLow, 0x1234);
    b.machine.reset(0);
    b.write(kMaskLow, b.read(kProbe));  // both words are 0
    CHECK(b.flags_are(0, 0));
}

TEST(snapshot_has_flags_and_mask) {
    ErrorBench b;
    b.write(kMaskHigh, 0x5678);
    b.errors->raise_in(ErrState::kModuleD5, ErrState::kUncorrectable);
    b.d5->on_change();
    b.read(kProbe);
    const auto before = b.machine.snapshot();
    b.clear();
    b.write(kMaskHigh, 0);
    b.machine.reset(0);
    b.machine.restore(before);
    CHECK(b.error_line->level());
    CHECK(b.flags_are(0, ErrState::kUncorrectable));
    CHECK_EQ(b.read(kMaskHigh), 0x5678u);
    b.write(kMaskLow, 0x5678);  // the value read before the snapshot
    CHECK(b.flags_are(ErrState::kCorrected, ErrState::kUncorrectable | ErrState::kCorrected));
}

// ---------------------------------------------------------------------- injection

TEST(injection) {
    ErrorBench b;
    CHECK_EQ(b.read(kProbe), 0u);
    CHECK_EQ(b.read(kProbe - 4), ~0u);
    CHECK_EQ(b.read(kProbe + 4), ~0u);
    b.write(kMaskLow, 0);  // the words are equal
    CHECK(b.flags_are(0, 0));

    b.write(kMaskLow, 0x10);
    const uint32_t value = b.read(kProbe);
    CHECK_EQ(value, 0u);
    CHECK(b.flags_are(0, 0));  // the read raises nothing
    b.write(kMaskLow, value);
    CHECK(b.flags_are(ErrState::kCorrected, ErrState::kCorrected));
    CHECK(b.error_line->level());
    CHECK_EQ(b.read(kMaskLow), 0x10u);  // dropped
    CHECK_EQ(b.errors->provoked, 1u);

    b.clear();
    CHECK(!b.error_line->level());
    b.write(kMaskLow, 0x20);
    CHECK_EQ(b.read(kMaskLow), 0x20u);
    CHECK(b.flags_are(0, 0));

    b.write(kMaskHigh, 0xA1B2'C3D4);
    CHECK_EQ(b.read(kProbe + 1, 1), 0xB2u);
    CHECK_EQ(b.read(kProbe - 2, 4), 0xFFFF'A1B2u);
    CHECK_EQ(b.read(kProbe + 2, 4), 0xC3D4'FFFFu);
    b.write(kMaskLow, 0xA1B2'C3D4);
    b.read(kProbe);
    b.write(kMaskLow, 1);
    CHECK(b.flags_are(0, 0));
}

// ---------------------------------------------------------------------- the flash's test words

TEST(test_words_as_a_unit_has_them) {
    ErrorBench b;
    const uint32_t words = map::kTestWords;
    CHECK_EQ(b.read(words), 0xFFFF'FFFEu);
    CHECK_EQ(b.read(words + 4), 0x7FFF'FFFFu);
    CHECK_EQ(b.read(words + 8), 0xFFFF'FFFFu);
    CHECK_EQ(b.read(words + 32 + 8), 2u);
    CHECK_EQ(b.read(words + 32 + 12), 0x4000'0000u);
    CHECK_EQ(b.read(words + 32 + 13, 1), 0u);
    CHECK_EQ(b.read(words + 32 * 127 + 24), 0xBFFF'FFFFu);
    CHECK_EQ(b.read(words + 32 * 127 + 31, 1), 0xFDu);
    CHECK_EQ(b.read(words + 2, 4), 0xFFFE'7FFFu);

    // Each data bit is the other way in four lines of one kind, once in each doubleword.
    for (unsigned bit = 0; bit < 64; bit++) {
        std::array<int, test_words::kDoublewordsPerLine> ones{};
        std::array<int, test_words::kDoublewordsPerLine> zeros{};
        for (uint32_t line = 0; line < test_words::kLines; line++) {
            if (((test_words::flipped_bits(line) >> bit) & 1) != 0) {
                (test_words::base_of(line) != 0 ? ones : zeros)[line % test_words::kDoublewordsPerLine]++;
            }
        }
        const std::array each = {1, 1, 1, 1};
        const std::array none = {0, 0, 0, 0};
        CHECK((ones == each && zeros == none) || (ones == none && zeros == each));
    }
}

TEST(test_words_uncached) {
    ErrorBench b;
    b.read(map::kTestWords + map::kTestWordsSize);
    b.read(map::kTestWords - 4);
    CHECK(b.flags_are(0, 0));
    b.read(map::kTestWords + 0x19);  // any byte of the line
    CHECK(b.flags_are(ErrState::kUncorrectable, 0));
    CHECK(!b.error_line->level());
    CHECK_EQ(b.flash->mcr(), kMcrAfterReset | kEer);
    b.clear();
    b.read(map::kTestWords + 0x19);  // and each time
    CHECK(b.flags_are(ErrState::kUncorrectable, 0));
    CHECK_EQ(b.window->reads(FlashTestWords::Read::Uncached), 2u);
}

TEST(test_words_cached) {
    ErrorBench b;
    b.machine.add(std::make_shared<mcore::CacheController>(),
                  {.base = mcore::CacheController::kBase, .size = mcore::CacheController::kSize});
    b.write(kCacheControl, 0xFF27);
    const auto load = [&b](uint32_t address) {  // as an engine does
        b.machine.cost.data(address, false);
        return b.machine.read(address, 4, kCode);
    };
    const uint32_t word = map::kTestWords + 0x50;
    CHECK_EQ(load(word), 0xFFFF'FFFBu);
    CHECK(b.flags_are(ErrState::kUncorrectable, ErrState::kUncorrectable));
    CHECK(b.eer());
    CHECK(b.error_line->level());
    b.clear();
    CHECK_EQ(load(word), 0xFFFF'FFFBu);
    CHECK_EQ(load(word + 4), 0xDFFF'FFFFu);
    CHECK(b.flags_are(0, 0));
    CHECK(!b.eer());
    CHECK(!b.error_line->level());
    CHECK_EQ(load(word + 0x10 - 0x20), 0xFFFF'FFFFu);  // the line's first half is another line of the cache
    CHECK(b.flags_are(ErrState::kUncorrectable, ErrState::kUncorrectable));
    CHECK_EQ(b.window->reads(FlashTestWords::Read::Fill), 2u);
    CHECK_EQ(b.window->reads(FlashTestWords::Read::Hit), 2u);

    // With no way for data they are read uncached.
    b.clear();
    b.write(kCacheControl, 0x0F25);
    load(word);
    CHECK(b.flags_are(ErrState::kUncorrectable, 0));
}

// What the program itself gets, on each engine: uncached loads, then a fill and a hit.
TEST(test_words_read_by_a_program) {
    for (const mcore::Engine engine : {mcore::Engine::Interpreter, mcore::Engine::Block, mcore::Engine::Jit}) {
        ErrorBench b(engine, {{kCode, {ld(2, 3, 0), ld(4, 3, 4), st(5, 6, 0), ld(2, 3, 0), ld(4, 3, 4), br(10, 10)}}});
        b.machine.add(std::make_shared<mcore::CacheController>(),
                      {.base = mcore::CacheController::kBase, .size = mcore::CacheController::kSize});
        b.machine.cpu.r[3] = map::kTestWords;
        b.machine.cpu.r[5] = 0xFF27;
        b.machine.cpu.r[6] = kCacheControl;
        b.run_ticks(5000);
        CHECK_EQ(b.machine.cpu.r[2], 0xFFFF'FFFEu);
        CHECK_EQ(b.machine.cpu.r[4], 0x7FFF'FFFFu);
        CHECK_EQ(b.window->reads(FlashTestWords::Read::Uncached), 2u);
        CHECK_EQ(b.window->reads(FlashTestWords::Read::Fill), 1u);
        CHECK_EQ(b.window->reads(FlashTestWords::Read::Hit), 1u);
    }
}

TEST(test_words_go_with_an_erase_of_their_block) {
    ErrorBench b;
    const auto set_time = [&b](double seconds) {
        b.machine.set_time(b.machine.now() + uint64_t(seconds * double(b.machine.cfg.tick_hz)));
        return b.read(kMcr) & 0x600;
    };
    const auto unlock = [&b] {
        b.write(kMcr + 0x04, 0xA1A11111);
        b.write(kMcr + 0x0C, 0xC3C33333);
        b.write(kMcr + 0x04, 0);
        b.write(kMcr + 0x0C, 0);
    };
    const auto erase = [&](uint32_t block) {
        b.write(kMcr, kMcrAfterReset | 4);
        b.write(kMcr + 0x10, 1u << block);
        b.flash->array_write(0, 4, 0);
        b.write(kMcr, kMcrAfterReset | 5);
        CHECK_EQ(set_time(0.3), 0x600u);
        b.write(kMcr, kMcrAfterReset | 4);
        b.write(kMcr, kMcrAfterReset);
    };
    const auto program = [&](uint32_t address, uint32_t high, uint32_t low) {
        b.write(kMcr, kMcrAfterReset | 0x10);
        b.write(address, high);  // the window's stores go to the controller too
        b.write(address + 4, low);
        b.write(kMcr, kMcrAfterReset | 0x11);
        const uint32_t status = set_time(0.002);
        b.write(kMcr, kMcrAfterReset | 0x10);
        b.write(kMcr, kMcrAfterReset);
        return status;
    };
    unlock();
    erase(1);
    CHECK(b.window->present());
    erase(0);
    CHECK(!b.window->present());
    CHECK_EQ(b.read(map::kTestWords), ~0u);
    CHECK(b.flags_are(0, 0));
    b.machine.reset(0);
    CHECK_EQ(b.read(map::kTestWords + 32 + 8), ~0u);
    CHECK(b.flags_are(0, 0));

    // Two programs of a doubleword give back what the chip's maker left in the first line.
    unlock();
    CHECK_EQ(program(map::kTestWords, 0xFFFF'FFFE, 0xFFFF'FFFF), 0x600u);
    b.read(map::kTestWords + 16);
    CHECK(b.flags_are(0, 0));
    CHECK_EQ(program(map::kTestWords, 0xFFFF'FFFF, 0x7FFF'FFFF), 0x400u);
    CHECK_EQ(b.read(map::kTestWords + 16), ~0u);
    CHECK(b.flags_are(ErrState::kUncorrectable, 0));
    CHECK_EQ(b.read(map::kTestWords), 0xFFFF'FFFEu);
    CHECK_EQ(b.read(map::kTestWords + 4), 0x7FFF'FFFFu);
    CHECK_EQ(program(map::kTestWords + 0x58, 0x0123'4567, 0x89AB'CDEF), 0x600u);
    CHECK_EQ(b.read(map::kTestWords + 0x58), 0x0123'4567u);
    CHECK_EQ(b.read(map::kTestWords + 0x5D, 1), 0xABu);
    CHECK_EQ(b.read(map::kTestWords + 0x5E), 0xCDEF'FFFFu);

    // A read over a line's end flags for the second line too.
    CHECK_EQ(program(map::kTestWords + 0x80, 0xFFFF'FFFE, 0xFFFF'FFFF), 0x600u);
    CHECK_EQ(program(map::kTestWords + 0x80, 0xFFFF'FFFF, 0x7FFF'FFFF), 0x400u);
    b.clear();
    CHECK_EQ(b.read(map::kTestWords + 0x7C), 0xFFFF'FFFFu);
    CHECK(b.flags_are(0, 0));
    CHECK_EQ(b.read(map::kTestWords + 0x7E), 0xFFFF'FFFFu);
    CHECK(b.flags_are(ErrState::kUncorrectable, 0));

    // Without the code the window reads the flash's bytes, and ones where it has none.
    b.clear();
    b.window->set_decoder(nullptr);
    CHECK_EQ(b.read(map::kTestWords + 4), 0x7FFF'FFFFu);
    CHECK(b.flags_are(0, 0));
    FlashTestWords alone(std::make_shared<ErrState>());
    alone.set_present(false);
    CHECK_EQ(alone.read(0, 4), ~0u);
}

// A store that no sequence of the controller takes is a store into the flash.
TEST(test_words_take_no_store) {
    ErrorBench b;
    b.write(map::kTestWords, 0);
    CHECK_EQ(b.read(map::kTestWords), 0xFFFF'FFFEu);
}

// ---------------------------------------------------------------------- defects

TEST(defects_by_their_count_in_the_word) {
    for (const mcore::Engine engine : {mcore::Engine::Interpreter, mcore::Engine::Block, mcore::Engine::Jit}) {
        ErrorBench b(engine, {{kCode, {ld(2, 3, 0), ld(4, 3, 4), br(4, 4)}}});
        b.write(kData, 0x1234'5678);
        b.write(kData + 4, 0x1234'5678);
        uint32_t snooped = 0;
        b.machine.set_snoop([&snooped](uint32_t, unsigned, uint32_t value) { snooped = value; });
        b.machine.cpu.r[3] = kData;
        b.defects->set({{.addr = kData, .flip = uint64_t{1} << 32}});
        b.run_ticks(5000);
        CHECK_EQ(b.machine.cpu.r[2], 0x1234'5678u);
        CHECK(b.flags_are(ErrState::kCorrected, ErrState::kCorrected));
        CHECK(b.error_line->level());
        CHECK_EQ(b.defects->corrected, 2u);  // the other half of the word is decoded with it

        b.defects->set({{.addr = kData, .flip = 3}});
        b.machine.set_pc(kCode);
        b.run_ticks(5000);
        CHECK_EQ(b.machine.cpu.r[2], 0x1234'5678u);
        CHECK_EQ(b.machine.cpu.r[4], 0x1234'567Bu);
        CHECK_EQ(snooped, 0x1234'567Bu);
        CHECK(b.flags_are(6, 6));
        CHECK_EQ(b.defects->uncorrectable, 2u);

        b.defects->set({});
        b.machine.set_pc(kCode);
        b.run_ticks(5000);
        CHECK_EQ(b.machine.cpu.r[4], 0x1234'5678u);
    }
}

TEST(defects_of_one_word_add_up) {
    const auto errors = std::make_shared<ErrState>();
    MemDefects defects(errors);
    defects.set({{.addr = 0x400100, .flip = uint64_t{1} << 32}, {.addr = 0x400104, .flip = uint64_t{1} << 33}});
    CHECK_EQ(defects.defects().size(), 1u);
    uint32_t value = 0x1234'5678;
    defects.on_read(0x400100, 4, value);
    CHECK_EQ(value, 0x1234'567Bu);
    CHECK_EQ(defects.corrected, 0u);
    CHECK_EQ(defects.uncorrectable, 1u);
    defects.set({{.addr = 0x400100, .flip = 1}, {.addr = 0x400100, .flip = 1}});
    CHECK(defects.defects().empty());
}

TEST(defects_of_a_read_across_two_words) {
    const auto errors = std::make_shared<ErrState>();
    MemDefects defects(errors);
    defects.set({{.addr = 0x400100, .flip = 3}, {.addr = 0x400108, .flip = uint64_t{3} << 56}});
    uint32_t value = 0;
    defects.on_read(0x400106, 4, value);
    CHECK_EQ(value, 0x0003'0300u);
    CHECK_EQ(defects.uncorrectable, 2u);
}

TEST(defect_fault_point) {
    ErrorBench b;
    common::FaultRecord fault = test::fault("soc.ecc.defect", "flip", test::window(1, 2));
    fault.effect.bits = 1;
    fault.effect.args = {{"addr", double(kData + 4)}};
    b.faults.attach(fault);
    fault.effect.args = {{"addr", double(kData)}};
    fault.effect.bits = 0x8000'0000;
    b.faults.attach(fault);
    b.faults.commit();
    b.faults.tick(1.5, b.defects->defect_point().phase());
    CHECK(b.defects->defects() ==
          (std::vector<MemDefects::Defect>{{.addr = kData, .flip = 0x8000'0000'0000'0001}}));
    const auto with = b.machine.snapshot();
    b.faults.tick(2.5, b.defects->defect_point().phase());
    CHECK(b.defects->defects().empty());
    CHECK_EQ(b.machine.read(kData, 4, 0), 0u);
    b.machine.restore(with);
    CHECK_EQ(b.machine.read(kData, 4, 0), 0x8000'0000u);
}

// ---------------------------------------------------------------------- upsets

TEST(upsets_at_an_instruction) {
    ErrorBench b(mcore::Engine::Block, {{kCode, {mov(1, 1), br(2, 0)}}});
    b.faults.attach(upset("xor", 1, {{"addr", kData}, {"size", 1}}, test::at_pc(kCode, 3, 100e-6, 500e-6)));
    b.faults.attach(upset("set", 0x5A, {{"addr", kData + 1}, {"size", 1}}, test::at_pc(kCode + 2, 1, 200e-6)));
    b.faults.commit();
    for (const uint32_t i : {0u, 1u}) {
        b.machine.on_pc(kCode + 2 * i, [&b, i](mcore::Machine& machine, uint32_t) {
            b.upsets->point().trigger(i, machine.seconds());
        });
    }
    b.run_us(50);
    CHECK_EQ(b.read(kData, 2), 0u);
    b.run_us(100);
    CHECK_EQ(b.read(kData, 2), 0x0100u);  // three times
    std::vector<uint8_t> state;
    b.faults.save(state);
    b.run_us(100);
    CHECK_EQ(b.read(kData, 2), 0x015Au);
    b.write(kData, 0, 2);
    b.run_us(100);
    CHECK_EQ(b.read(kData, 2), 0u);  // once
    const uint8_t* in = state.data();
    b.faults.load(in);  // the counts as they were: the second has not happened
    b.run_us(1);
    CHECK_EQ(b.read(kData, 2), 0x005Au);
}

TEST(upsets_by_time) {
    ErrorBench b;
    const common::Activation once = test::once(1);
    b.write(kData, kData + 0x40);  // a pointer
    b.write(kData + 0x10, 0x1122'3344);
    b.faults.attach(upset("xor", 0xFF, {{"addr", kData + 0x10}}, once));
    b.faults.attach(upset("set", 0xABCD, {{"ptr", kData}, {"addr", 4}, {"size", 2}}, once));
    b.faults.attach(upset("fill", 0xEE, {{"addr", kData + 0x20}, {"size", 5}}, once));
    b.faults.attach(upset("set", 1, {{"addr", kData + 0x30}, {"size", 3}}, once));  // no such size
    b.faults.attach(upset("hold", 7, {{"addr", kData + 0x38}}, test::window(2, 3)));
    b.faults.commit();
    const auto tick = [&b](double now) { b.faults.tick(now, common::FaultPhase::Upsets); };
    tick(0.5);
    CHECK_EQ(b.read(kData + 0x10), 0x1122'3344u);
    tick(1);
    tick(1.5);
    CHECK_EQ(b.read(kData + 0x10), 0x1122'33BBu);
    CHECK_EQ(b.read(kData + 0x44), 0xABCD'0000u);
    CHECK_EQ(b.read(kData + 0x20), 0xEEEE'EEEEu);
    CHECK_EQ(b.read(kData + 0x24), 0xEE00'0000u);
    CHECK_EQ(b.read(kData + 0x30), 0u);
    CHECK_EQ(b.read(kData + 0x38), 0u);
    for (const double now : {2.0, 2.5}) {
        tick(now);
        CHECK_EQ(b.read(kData + 0x38), 7u);
        b.write(kData + 0x38, 0);
    }
    tick(3);
    CHECK_EQ(b.read(kData + 0x38), 0u);
}

// ---------------------------------------------------------------------- the MISR

TEST(misr_step) {
    CHECK_EQ(Misr::step(0, 0x1234'5678), 0x1234'5678u);
    CHECK_EQ(Misr::step(0x8000'0000, 0), 0x0040'0007u);
    CHECK_EQ(Misr::step(0x4000'0000, 0xFF), 0x8000'00FFu);
}

TEST(misr_takes_the_words_that_the_program_loads) {
    constexpr uint32_t kCtl = map::kMisr;
    constexpr uint32_t kSignature = map::kMisr + 4;
    for (const mcore::Engine engine : {mcore::Engine::Interpreter, mcore::Engine::Block, mcore::Engine::Jit}) {
        // Loads of the RAM, the flash and a register, one of a byte and one of a halfword
        ErrorBench b(engine, {{kCode, {ld(2, 3, 0), ldb(2, 3, 1), ld(2, 4, 0), ldh(2, 4, 2), ld(2, 5, 0), ld(2, 3, 4),
                                       br(12, 12)}},
                              {0x8000, {0x89AB, 0xCDEF}}});
        b.write(kData, 0xF123'4567);
        b.write(kData + 4, 0x0F1E'2D3C);
        b.machine.cpu.r[3] = kData;
        b.machine.cpu.r[4] = 0x8000;
        b.machine.cpu.r[5] = map::kReset;
        b.write(kCtl, 1);
        CHECK_EQ(b.read(kCtl), 1u);
        b.run_ticks(5000);
        const std::vector<uint8_t> bytes = {0xF1, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF, 0x0F, 0x1E, 0x2D, 0x3C};
        const uint32_t expected = Misr::over(bytes);
        CHECK_EQ(b.read(kSignature), expected);

        b.write(kCtl, 0);
        b.machine.read(kData, 4, 0);
        CHECK_EQ(b.read(kSignature), expected);  // kept while stopped
        b.write(kCtl, 1);
        const auto running = b.machine.snapshot();
        b.machine.read(kData, 4, 0);
        CHECK_EQ(b.read(kSignature), Misr::step(expected, 0xF123'4567));
        b.machine.reset(0);
        CHECK_EQ(b.read(kCtl), 0u);
        CHECK_EQ(b.read(kSignature), 0u);
        b.machine.read(kData, 4, 0);
        CHECK_EQ(b.read(kSignature), 0u);
        b.machine.restore(running);
        b.machine.read(kData, 4, 0);
        CHECK_EQ(b.read(kSignature), Misr::step(expected, 0xF123'4567));
        b.write(kSignature, 0xFFFF'FFFF);
        CHECK_EQ(b.read(kSignature), 0u);
        CHECK_EQ(b.read(map::kMisr + 8), 0u);
        CHECK(b.machine.mem.reach(map::kMisr + 0xC, 4, false) == mcore::MemoryMap::Reach::Unmapped);
    }
}
