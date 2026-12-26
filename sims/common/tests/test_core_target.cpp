// The parts every core's target is made of: data watches, and the checks the compiler makes of a core's description and
// its registers' table. The targets themselves are tested with their cores (cpu/*/tests/test_target.cpp).
#include <array>
#include <vector>

#include "common/debug/core_target.h"
#include "mctest/test.h"

using namespace sim::common;

namespace {

struct File {
    uint64_t value = 0;
};
using Row = Register<File>;
constexpr Row kGood{.name = "a", .read = [](File& f, size_t) { return f.value; }};
static_assert(registers_are_sound(std::array{kGood}));
static_assert(!registers_are_sound(std::array{kGood, kGood}), "a name twice");
static_assert(!registers_are_sound(std::array{Row{.name = "", .read = kGood.read}}), "no name");
static_assert(!registers_are_sound(std::array{Row{.name = "a"}}), "cannot be read");

constexpr CoreInfo kCore{.cpu = "x", .address_digits = 6, .pc_mask = 0xFFFF};
static_assert(core_is_sound(kCore) && kCore.address_end() == 0x100'0000 && kCore.data_end() == 0x100'0000);
static_assert(!core_is_sound({.cpu = "", .address_digits = 6}), "no name");
static_assert(!core_is_sound({.cpu = "x"}), "no addresses");
static_assert(!core_is_sound({.cpu = "x", .address_digits = 9}), "addresses past 32 bits");
static_assert(!core_is_sound({.cpu = "x", .address_digits = 8, .pc_unit = 2}), "a pc past 32 bits");
static_assert(!core_is_sound({.cpu = "x", .address_digits = 4, .data_base = 0xFF00, .data_size = 0x101}),
              "data past the last address");

struct NotAMachine {
    struct Snapshot {};
};
static_assert(!DebuggedMachine<NotAMachine>);

static_assert(target_stop_kind(StopKind::Watch) == TargetStopKind::PcWatch);
static_assert(target_stop_kind(StopKind::Break) == TargetStopKind::DataWatch);
static_assert(target_stop_kind(StopKind::Exit) == TargetStopKind::Exit);
static_assert(target_stop_kind(StopKind::Illegal) == TargetStopKind::Fault);
static_assert(target_stop_kind(StopKind::Checkstop) == TargetStopKind::Fault);
static_assert(target_stop_kind(StopKind::Limit) == TargetStopKind::Time);
static_assert(target_stop_kind(StopKind::Sleep) == TargetStopKind::Time);

}  // namespace

TEST(a_watch_covers_its_first_byte_and_not_its_end) {
    DataWatches watches;
    CHECK(watches.empty());
    std::vector<uint64_t> seen;
    const auto note = [&seen](uint64_t address, uint8_t, bool) {
        seen.push_back(address);
        return address == 0x11;
    };
    const int id = watches.add({.begin = 0x10, .end = 0x12, .on_read = false, .on_write = true, .fn = note});
    CHECK(!watches.accessed(0x0F, 0, true) && !watches.accessed(0x10, 0, true));
    CHECK(watches.accessed(0x11, 0, true));
    CHECK(!watches.accessed(0x12, 0, true) && !watches.accessed(0x11, 0, false));  // past it, and a read
    CHECK(seen == std::vector<uint64_t>({0x10, 0x11}));
    CHECK(watches.overlap(0x11, 0x20) && !watches.overlap(0x12, 0x20) && !watches.overlap(0, 0x10));
    watches.remove(id + 1);
    CHECK(!watches.empty());
    watches.remove(id);
    CHECK(watches.empty());
}

TEST(every_watch_on_a_byte_is_told_and_an_id_is_not_used_again) {
    DataWatches watches;
    int told = 0;
    const DataWatch watch{.begin = 0, .end = 1, .fn = [&told](uint64_t, uint8_t, bool) { return ++told == 1; }};
    const int first = watches.add(watch);
    CHECK(watches.add(watch) != first);
    CHECK(watches.accessed(0, 0, true));
    CHECK_EQ(told, 2);
    watches.remove(first);
    CHECK(watches.add({.begin = 0, .end = 1, .fn = {}}) != first);  // and one without a function is only covered
    CHECK(!watches.accessed(0, 0, true));
}

TEST(a_watch_of_nothing_overlaps_nothing) {
    DataWatches watches;
    watches.add({});
    CHECK(!watches.accessed(0, 0, true) && !watches.overlap(0, 0x1000));
}
