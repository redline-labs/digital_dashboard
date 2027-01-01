// The pages that are storage, the flash module's, and the core's own space as software finds it on this chip.
#include <memory>

#include "mcore/cache.h"
#include "mcore/mpu.h"
#include "mctest/test.h"
#include "system_bench.h"

using namespace sim;
using namespace sim::sc560002;
using sim::sc560002::test::SystemBench;
using Reach = mcore::MemoryMap::Reach;

TEST(plain_page) {
    SystemBench b;
    constexpr uint32_t kBase = map::kDataFlash;
    const auto page = std::make_shared<PlainPage>("plain", 0x100, 0xFF);
    page->force_bits(0x21, 0x80, 0x01);
    b.machine.add(page, {.base = kBase, .size = map::kPage});
    b.machine.reset(0);

    b.write(kBase + 0x10, 0x1122'3344);
    b.write(kBase + 0x12, 0xAB, 1);
    CHECK_EQ(b.read(kBase + 0x10), 0x1122'AB44u);
    CHECK_EQ(b.read(kBase + 0x12, 2), 0xAB44u);
    CHECK_EQ(b.read(kBase + 0x14), 0xFFFF'FFFFu);

    b.write(kBase + 0x20, 0x0101'0101);
    CHECK_EQ(b.read(kBase + 0x21, 1), 0x80u);
    CHECK_EQ(b.read(kBase + 0x20), 0x0180'0101u);
    CHECK_EQ(b.read(kBase + 0x22, 2), 0x0101u);
    CHECK_EQ(b.bad(), 0u);

    const auto written = b.machine.snapshot();
    b.machine.reset(0);
    CHECK_EQ(b.read(kBase + 0x10), 0xFFFF'FFFFu);
    b.machine.restore(written);
    CHECK_EQ(b.read(kBase + 0x10), 0x1122'AB44u);

    b.write(kBase + 0xFE, 0x5566'7788);  // over the end of the bytes
    CHECK_EQ(b.read(kBase + 0xFE), 0x5566'0000u);
    CHECK_EQ(b.bad(mcore::BadAccessKind::PastBlock), 2u);
}

TEST(flash_module_answers_at_twelve_bytes) {
    SystemBench b;
    constexpr uint32_t kBase = map::kFlashModule;
    CHECK_EQ(b.read(kBase), 0x0608'0000u);
    CHECK_EQ(b.read(kBase + 4), 0x0088'4DA7u);
    CHECK_EQ(b.read(kBase + 6, 1), 0x4Du);
    CHECK_EQ(b.read(kBase + 8), 0u);
    b.write(kBase, 0x0608 & ~0x20, 2);
    b.write(kBase + 8, 0, 2);
    CHECK_EQ(b.read(kBase, 2), 0x0608u);
    CHECK_EQ(b.bad(), 0u);
    for (const uint32_t address : {0xFF000Cu, 0xFF0100u, 0xFF8000u, 0xFFFC00u, 0xFFFFFCu}) {
        CHECK(b.machine.mem.reach(address, 1, false) == Reach::Unmapped);
        CHECK(b.machine.mem.reach(address, 4, true) == Reach::Unmapped);
    }
    CHECK(b.machine.mem.reach(kBase + 0xA, 2, false) == Reach::Plain);
    CHECK(b.machine.mem.reach(kBase + 0xA, 4, false) != Reach::Plain);
}

// Of the core's tests, mcore/tests/test_cache.cpp and test_machine.cpp, those say the rest.
TEST(core_space_repeats_and_resets) {
    SystemBench b;
    b.machine.add(std::make_shared<mcore::Mpu>(), {.base = mcore::Mpu::kBase, .size = mcore::Mpu::kSize});
    b.machine.add(std::make_shared<mcore::CacheController>(),
                  {.base = mcore::CacheController::kBase, .size = mcore::CacheController::kSize});
    b.machine.add(std::make_shared<mcore::CoreSpaceTail>(),
                  {.base = mcore::CoreSpaceTail::kBase, .size = mcore::CoreSpaceTail::kSize});
    constexpr uint32_t kMpu = mcore::Mpu::kBase;
    constexpr uint32_t kCache = mcore::CacheController::kBase;

    for (const uint32_t offset : {0x00u, 0x04u, 0x08u, 0x20u, 0x104u}) {
        CHECK_EQ(b.read(kMpu + offset), 0u);
    }
    b.write(kMpu + 0x0C, 0x1234'5678);
    CHECK_EQ(b.read(kMpu + 0x1CC), 0x1234'5678u);  // the registers, every 0x40 up to +0x1FF
    b.write(kMpu + 0x204, 0x1234'5678);
    CHECK_EQ(b.read(0xFFF7'F204), 0x1234'5678u);  // all of them, every 1 KB
    CHECK_EQ(b.read(kMpu + 0x004), 0u);
    b.write(kMpu, 2);  // bit 1 of CONTROL does not stay
    CHECK_EQ(b.read(kMpu), 0u);
    b.write(0xFFF1'0000, 0x1F00);
    CHECK_EQ(b.read(kMpu), 0x1F00u);
    b.write(0xFFF7'FC00, 0);
    CHECK_EQ(b.read(kMpu), 0u);
    b.write(0xFFF2'03FC, 0x0102'0304);  // +0x300 on keeps what is written
    CHECK_EQ(b.read(kMpu + 0x7FC), 0x0102'0304u);

    b.write(kCache, 0xFF27);
    CHECK_EQ(b.read(kCache + 0xFFC), 0x4000'FF25u);  // one word, over 4 KB
    CHECK_EQ(b.read(kCache + 0x800, 2), 0x4000u);
    b.write(kCache + 0x8000, 0);
    b.write(mcore::CoreSpaceTail::kBase, 0);
    CHECK_EQ(b.read(kCache), 0x4000'FF25u);
    b.machine.reset(0);
    CHECK_EQ(b.read(kCache), 0x4000'0000u);

    // Nothing above the cache: the word that the fetch had last.
    b.machine.cost.state.seq = 2;  // not a change of flow's target
    for (const uint32_t address : {kCache + 0x1000, kCache + 0x8000, 0xFFF9'0000u, 0xFFFC'0000u, 0xFFFF'FFFCu}) {
        CHECK_EQ(b.machine.read(address, 4, 0x102), b.read(0x108));
        CHECK_EQ(b.machine.read(address, 4, 0x100), b.read(0x104));
    }
}
