// The timer modules: what their counters count and when they stand, the compares, the captures, the flags with their
// interrupt sources, and accesses of every width. Times in microseconds unless it says cycles; a core cycle is 12.5 ns.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>

#include "common/model_gap.h"
#include "mctest/test.h"
#include "timer_bench.h"

using namespace sim;
using namespace sim::sc560002;
using sc560002::test::TimerBench;

namespace {

constexpr uint32_t kD8 = map::kMiosD8;
constexpr uint32_t kF8 = map::kMiosF8;

// Registers, by offset.
constexpr uint32_t kCount = 0x000;
constexpr uint32_t kControlHigh = 0x00E;
constexpr uint32_t kControlLow = 0x00F;
constexpr uint32_t kData4 = 0x020;
constexpr uint32_t kControl4 = 0x02E;
constexpr uint32_t kData16 = 0x080;
constexpr uint32_t kControl16 = 0x08E;
constexpr uint32_t kData18 = 0x090;
constexpr uint32_t kControl18 = 0x09E;
constexpr uint32_t kCompare32 = 0x100;
constexpr uint32_t kControl32 = 0x106;
constexpr uint32_t kCompare34 = 0x110;
constexpr uint32_t kControl34 = 0x116;
constexpr uint32_t kCount44 = 0x160;
constexpr uint32_t kLatch44 = 0x162;
constexpr uint32_t kControl44High = 0x166;
constexpr uint32_t kControl44Low = 0x167;
constexpr uint32_t kCompare46 = 0x170;
constexpr uint32_t kB46 = 0x172;
constexpr uint32_t kControl46Duplicate = 0x174;
constexpr uint32_t kControl46 = 0x176;
constexpr uint32_t kModule = 0x206;
constexpr uint32_t kPrescalerHigh = 0x216;
constexpr uint32_t kPrescalerLow = 0x217;
// The flags of the submodules 0 to 15, 16 to 31 and 32 to 47: status, then enable.
constexpr uint32_t kFlags0 = 0x300;
constexpr uint32_t kFlags16 = 0x340;
constexpr uint32_t kFlags32 = 0x380;
constexpr uint32_t kEnable = 4;

constexpr uint32_t kFlag32 = 1u << 0;
constexpr uint32_t kFlag34 = 1u << 2;
constexpr uint32_t kFlag44 = 1u << 12;
constexpr uint32_t kFlag46 = 1u << 14;
constexpr uint32_t kFlag47 = 1u << 15;

// What a unit's registers hold, by offset.
struct Unit : TimerBench {
    explicit Unit(uint32_t base = kD8, uint32_t divide = kMicrosecond) : base_(base) {
        start_counters(base, divide);
    }

    uint32_t get(uint32_t offset, unsigned size = 2) {
        return read(base_ + offset, size);
    }
    void put(uint32_t offset, unsigned size, uint32_t value) {
        write(base_ + offset, size, value);
    }
    uint32_t count() {
        return get(kCount, 4);
    }
    bool flag(uint32_t group, uint32_t bit) {
        return (get(group) & bit) != 0;
    }
    Mios& mios() {
        return base_ == kD8 ? *d8 : *f8;
    }

   private:
    uint32_t base_;
};

// The log's text while it lives, with every model gap to be told anew.
class LogCapture {
   public:
    LogCapture() : previous_(spdlog::default_logger()) {
        spdlog::set_default_logger(
            std::make_shared<spdlog::logger>("capture", std::make_shared<spdlog::sinks::ostream_sink_mt>(text_)));
        model_gap::reset_all();
    }
    ~LogCapture() {
        spdlog::set_default_logger(previous_);
    }
    LogCapture(const LogCapture&) = delete;
    LogCapture& operator=(const LogCapture&) = delete;

    std::string take() {
        std::string text = text_.str();
        text_.str("");
        return text;
    }

   private:
    std::ostringstream text_;
    std::shared_ptr<spdlog::logger> previous_;
};

}  // namespace

// ---------------------------------------------------------------------- the counters

// Both need the prescaler to run and their clock select at it, and go on from where they stopped.
TEST(counters_stand_until_their_clock_runs) {
    Unit u;
    u.put(kPrescalerHigh, 1, 0);
    u.put(kCount, 4, 0);
    u.at(100 * u.us);
    CHECK_EQ(u.count(), 0u);
    CHECK(!u.mios().counter_runs() && !u.mios().modulus_runs());

    u.put(kPrescalerHigh, 1, 0x80);
    u.at(200 * u.us);
    CHECK_EQ(u.count(), 100u);
    CHECK_EQ(u.get(kCount44), 100u);
    for (const uint32_t select : {0x00u, 0x02u, 0x04u}) {
        u.put(kControlHigh, 1, select);
        u.at(u.machine.now() + 100 * u.us);
        CHECK_EQ(u.count(), 100u);
    }
    CHECK_EQ(u.get(kCount44), 400u);
    u.put(kControlHigh, 1, 0x06);
    u.at(550 * u.us);
    CHECK_EQ(u.count(), 150u);

    // MCR.STOP holds only what has its freeze enable set
    u.put(kModule, 2, 0x8000);
    u.at(600 * u.us);
    CHECK_EQ(u.count(), 200u);
    u.put(kControlHigh, 1, 0x26);
    u.at(700 * u.us);
    CHECK_EQ(u.count(), 200u);
    CHECK_EQ(u.get(kCount44), 600u);
    u.put(kPrescalerHigh, 1, 0xC0);  // the prescaler's holds both
    u.at(800 * u.us);
    CHECK_EQ(u.get(kCount44), 600u);
    u.put(kModule, 2, 0);
    u.at(850 * u.us);
    CHECK_EQ(u.count(), 250u);
    CHECK_EQ(u.get(kCount44), 650u);
}

// The counts stay, and the prescales.
TEST(reset_stops_the_counters) {
    for (const bool by_program : {true, false}) {
        Unit u;
        u.put(kFlags32 + kEnable, 2, 0xFFFF);
        u.put(kCompare32, 4, 100);
        u.put(kControl46, 2, 0x0405);
        u.at(500 * u.us);
        CHECK(u.intc->line(44));
        if (by_program) {
            u.put(kModule, 2, 0x5000);
            CHECK_EQ(u.get(kModule), 0x4000u);  // RST reads 0
            CHECK_EQ(u.get(0x22A), 0u);
        } else {
            u.mios().reset();
            CHECK_EQ(u.get(kModule), 0u);
            CHECK_EQ(u.get(0x22A), 1u);
        }
        CHECK(!u.mios().counter_runs() && !u.mios().modulus_runs());
        CHECK(!u.mios().pwm_pin());
        CHECK(!u.intc->line(44));
        CHECK_EQ(u.get(kFlags32, 4), 0u);
        CHECK_EQ(u.get(kFlags32 + kEnable), 0u);
        CHECK_EQ(u.get(kControl46), 0u);
        CHECK_EQ(u.get(kControlHigh), 0x100u - 80);
        CHECK_EQ(u.get(kControl44High), 0x100u - 80);
        CHECK_EQ(u.get(kPrescalerHigh), 0u);
        u.at(600 * u.us);
        CHECK_EQ(u.count(), 500u);
        CHECK_EQ(u.get(kCount44), 500u);
        u.put(kPrescalerHigh, 2, 0x8001);
        u.put(kControlHigh, 1, 0x06);
        u.at(700 * u.us);
        CHECK_EQ(u.count(), 600u);
    }
}

// PSL divides by 1 to 15, and 0 by 16. What a unit counted over 40,000 cycles, with the reads' own (November 2026).
TEST(prescaler_divides) {
    Unit u(kD8, 1);
    struct Measured {
        uint32_t select;
        uint32_t counted;
    };
    constexpr Measured kMeasured[] = {{1, 40024}, {2, 20012}, {3, 13341}, {4, 10006}, {15, 2668}, {0, 2501}};
    const auto counted = [&](uint32_t select) {
        u.put(kPrescalerLow, 1, select);
        u.put(kCount, 4, 0);
        u.at(u.machine.now() + 40'000 * u.cycle);
        return u.count();
    };
    for (uint32_t select = 0; select < 16; ++select) {
        CHECK_EQ(counted(select), 40'000 / (select == 0 ? 16 : select));
    }
    for (const Measured& m : kMeasured) {
        CHECK(std::abs(double(counted(m.select)) / double(m.counted) - 1) < 0.002);
    }

    // CP divides after it: at 24 MHz 4 x 2 cycles are 333 ns
    u.machine.set_core_clock(24'000'000);
    u.put(kControl44Low, 1, 0xFE);
    u.put(kPrescalerLow, 1, 4);
    u.put(kCount44, 2, 0);
    const uint64_t start = u.machine.now();
    const uint64_t end = start + 8 * 0x6021 * u.machine.ticks_per_core_cycle();
    u.at(end - 1);
    CHECK_EQ(u.get(kCount44), 0x6020u);
    u.at(end);
    CHECK_EQ(u.get(kCount44), 0x6021u);
    CHECK_EQ(end - start, 1'968'720u);  // 8.203 ms
}

// A new divide keeps the place in the count; a new CP, also the same, starts a count.
TEST(prescaler_changes_within_a_count) {
    Unit u(kD8, 1);
    u.put(kPrescalerLow, 1, 2);
    u.put(kCount, 4, 100);
    u.at(u.cycle);
    u.put(kPrescalerLow, 1, 4);
    u.at(3 * u.cycle);
    CHECK_EQ(u.count(), 100u);
    u.at(4 * u.cycle);  // three of four
    CHECK_EQ(u.count(), 101u);
    u.at(8 * u.cycle);
    CHECK_EQ(u.count(), 102u);

    u.at(11 * u.cycle);
    u.put(kControlLow, 1, 0xFF);
    u.at(14 * u.cycle);
    CHECK_EQ(u.count(), 102u);
    u.at(15 * u.cycle);
    CHECK_EQ(u.count(), 103u);

    // further into it than the new one is long: at its last cycle
    u.at(18 * u.cycle);
    u.put(kPrescalerLow, 1, 2);
    CHECK_EQ(u.count(), 103u);
    u.at(19 * u.cycle);
    CHECK_EQ(u.count(), 104u);
}

TEST(counters_follow_the_core_clock) {
    Unit u;
    u.put(kFlags32 + kEnable, 2, kFlag32);
    u.put(kCompare32, 4, 1500);
    u.at(1000 * u.us + u.us / 2);
    CHECK_EQ(u.count(), 1000u);
    u.machine.set_core_clock(40'000'000);
    const uint64_t changed = u.machine.now();  // the other 40 cycles now take 1 us
    CHECK_EQ(u.mios().count(changed + u.us - 1), 1000u);
    CHECK_EQ(u.mios().count(changed + u.us), 1001u);
    CHECK_EQ(u.mios().mm_count(changed + 3 * u.us), 1002u);
    const uint64_t match = changed + u.us + 499 * 2 * u.us;
    CHECK_EQ(u.mios().next_event(), match);
    u.at(match - 1);
    CHECK(!u.intc->line(44));
    u.at(match);
    CHECK(u.intc->line(44));
}

// A write of the 24-bit counter is what it goes on from, now and at each overflow.
TEST(counter_keeps_24_bits_and_reloads) {
    constexpr uint32_t kLoaded = 0x34'5678;
    constexpr uint64_t kPeriod = (1u << 24) - kLoaded;
    Unit u;
    u.at(100 * u.us);
    u.put(kCount, 4, 0x1234'5678);
    CHECK_EQ(u.count(), kLoaded);
    u.at((100 + kPeriod - 1) * u.us);
    CHECK_EQ(u.count(), 0xFF'FFFFu);
    CHECK_EQ(u.get(kFlags0), 0u);
    u.at((100 + kPeriod) * u.us);
    CHECK_EQ(u.count(), kLoaded);
    CHECK_EQ(u.get(kFlags0), 1u);
    u.at((100 + 2 * kPeriod + 5) * u.us);
    CHECK_EQ(u.count(), kLoaded + 5);

    u.put(kControlHigh, 1, 0);
    u.put(kCount + 1, 1, 0xAB);
    u.put(kCount + 2, 2, 0xCDEF);
    u.at(u.machine.now() + 100 * u.us);
    CHECK_EQ(u.count(), 0xAB'CDEFu);
}

TEST(modulus_latch_loads_at_the_overflow) {
    Unit u(kF8);
    u.put(kCount44, 2, 0xFFF0);
    CHECK_EQ(u.get(kLatch44), 0xFFF0u);
    u.at(15 * u.us);
    CHECK_EQ(u.get(kCount44), 0xFFFFu);
    CHECK(!u.flag(kFlags32, kFlag44));
    u.at(16 * u.us);
    CHECK_EQ(u.get(kCount44), 0xFFF0u);
    CHECK(u.flag(kFlags32, kFlag44));
    u.at(36 * u.us);
    CHECK_EQ(u.get(kCount44), 0xFFF4u);

    u.put(kLatch44, 2, 0xFFF8);
    u.at(47 * u.us);
    CHECK_EQ(u.get(kCount44), 0xFFFFu);
    u.at(48 * u.us);
    CHECK_EQ(u.get(kCount44), 0xFFF8u);
    u.at(56 * u.us);
    CHECK_EQ(u.get(kCount44), 0xFFF8u);

    // what lies below the latch is not reached again
    u.put(kFlags32, 2, 0xFFFF);
    u.put(kControl46, 2, 7);
    u.put(kCompare46, 2, 0x1000);
    u.at(200 * u.us);
    CHECK(!u.flag(kFlags32, kFlag47));
    u.put(kCompare46, 2, 0xFFFA);
    u.at(201 * u.us);
    CHECK(!u.flag(kFlags32, kFlag47));
    u.at(202 * u.us);
    CHECK(u.flag(kFlags32, kFlag47));
}

// The times that it gives against counting, with a latch above the count and one below.
TEST(counter_gives_the_times_of_its_counts) {
    constexpr uint32_t kTop = 15;
    for (const uint32_t latch : {4u, 12u}) {
        ModulusCounter counter(kTop);
        counter.set_period(3, 2);
        counter.write_count(10, 8);
        counter.write_latch(10, latch);
        CHECK_EQ(counter.next_time_of(10, 9), kNever);
        CHECK_EQ(counter.next_overflow(10), kNever);
        counter.run(10, true);
        for (uint64_t t = 10; t < 200; ++t) {
            std::vector<uint64_t> next(kTop + 1, kNever);
            uint64_t overflow = kNever;
            for (uint64_t later = t + 200; later > t; --later) {
                const uint32_t before = counter.at(later - 1);
                const uint32_t count = counter.at(later);
                if (count != before) {
                    next[count] = later;
                    overflow = before == kTop ? later : overflow;
                }
            }
            CHECK_EQ(counter.next_overflow(t), overflow);
            for (uint32_t value = 0; value <= kTop; ++value) {
                CHECK_EQ(counter.next_time_of(t, value), next[value]);
            }
        }
    }
}

// ---------------------------------------------------------------------- compares with the 24-bit counter

// At every pass of the count, without another write and in mode 0.
TEST(compare24_matches_at_every_pass) {
    Unit u(kD8, 1);
    const uint64_t wrap = (uint64_t{1} << 24) * u.cycle;
    u.put(kFlags32 + kEnable, 2, kFlag32 | kFlag34);
    const auto matches_at = [&](uint64_t t) {
        u.at(t - 1);
        const bool early = u.intc->line(44);
        u.at(t);
        const bool matched = u.intc->line(44);
        u.put(kFlags32, 2, kFlag32);
        return !early && matched && !u.intc->line(44);
    };
    u.put(kCompare32, 4, 0x0100'03E8);  // it keeps 24 bits
    CHECK_EQ(u.get(kCompare32, 4), 1000u);
    const uint64_t first = 1000 * u.cycle;
    CHECK(matches_at(first));
    CHECK(matches_at(first + wrap));

    // one count behind the counter: a whole pass later, less that count
    const uint64_t behind = first + wrap + 1000 * u.cycle;
    u.at(behind);
    u.put(kCompare32, 4, u.count() - 1);
    CHECK(matches_at(behind + wrap - u.cycle));

    // the sum of a count near the top and an interval: after the overflow
    const uint64_t near_top = first + 3 * wrap - 1000 * u.cycle - 0x100 * u.cycle;
    u.at(near_top);
    CHECK_EQ(u.count(), 0xFF'FF00u);
    u.put(kCompare32, 4, u.count() + 0x200);
    CHECK(matches_at(near_top + 0x200 * u.cycle));
}

TEST(compare24_control) {
    Unit u;
    u.put(kControl34, 2, 0x2402);  // FORCA and FORCB read 0
    CHECK_EQ(u.get(kControl34), 0x2002u);
    u.put(kControl34, 2, 0x0200);
    CHECK_EQ(u.get(kControl34), 0u);

    u.put(kControl32, 2, 0x2000);  // FREN
    u.put(kCompare32, 4, 150);
    u.put(kCompare34, 4, 150);
    u.put(kModule, 2, 0x8000);
    u.at(250 * u.us);
    CHECK_EQ(u.get(kFlags32), kFlag34);
}

// ---------------------------------------------------------------------- the compare with an output

// Once for each write of its register, after the mode's (measured: one flag over five wraps).
TEST(pwm_compare_matches_once) {
    Unit u(kD8, 1);
    u.at(1000 * u.cycle);
    constexpr uint64_t kWrap = 65'536;
    const auto flags_within = [&](uint64_t cycles) {
        uint32_t flags = 0;
        for (uint64_t c = 0; c < cycles; c += 16) {
            u.at(u.machine.now() + 16 * u.cycle);
            if (u.flag(kFlags32, kFlag47)) {
                ++flags;
                u.put(kFlags32, 2, kFlag47);
                u.put(kB46, 2, flags);  // (any other write does not bring it back)
            }
        }
        return flags;
    };
    const auto set_ahead = [&] { u.put(kCompare46, 2, (u.get(kCount44) + 2000) & 0xFFFF); };

    u.put(kControl46, 2, 7);
    set_ahead();
    CHECK_EQ(flags_within(5 * kWrap), 1u);
    set_ahead();
    CHECK_EQ(flags_within(2 * kWrap), 1u);

    u.put(kControl46, 2, 0);
    set_ahead();
    u.put(kControl46, 2, 7);
    CHECK_EQ(flags_within(2 * kWrap), 0u);

    set_ahead();
    u.put(kControl46, 2, 0);
    u.put(kControl46, 2, 7);
    CHECK_EQ(flags_within(2 * kWrap), 0u);

    // the count as it is: at its next pass
    u.put(kCompare46, 2, u.get(kCount44));
    CHECK_EQ(flags_within(kWrap / 2), 0u);
    CHECK_EQ(flags_within(kWrap), 1u);
}

// (and it waits for its counter, and while it is frozen)
TEST(pwm_compare_waits_for_its_counter) {
    Unit u;
    u.put(kControl44High, 1, 0);
    u.put(kCount44, 2, 0);
    u.put(kControl46, 2, 0x2007);
    u.put(kCompare46, 2, 10);
    u.at(70'000 * u.us);
    CHECK(!u.flag(kFlags32, kFlag47));
    u.put(kControl44High, 1, 0x06);
    u.put(kModule, 2, 0x8000);
    u.at(70'010 * u.us);
    CHECK(!u.flag(kFlags32, kFlag47));
    u.put(kCount44, 2, 0);
    u.put(kModule, 2, 0);
    u.at(70'020 * u.us - 1);
    CHECK(!u.flag(kFlags32, kFlag47));
    u.at(70'020 * u.us);
    CHECK(u.flag(kFlags32, kFlag47));
}

// What a match sets in each mode, and the control register after it. Mode 5 and 7 as measured, 4 as in the manual.
TEST(pwm_compare_modes) {
    Unit u(kD8, 1);
    struct Result {
        uint32_t flags;
        uint32_t control;
        bool operator==(const Result&) const = default;
    };
    const auto run = [&](uint32_t mode) {
        u.put(kControl46, 2, 0x2000);
        u.put(kControl46, 2, 0x2000 | mode);
        u.put(kCompare46, 2, (u.get(kCount44) + 2000) & 0xFFFF);
        u.at(u.machine.now() + 3000 * u.cycle);
        const Result result{u.get(kFlags32) & (kFlag46 | kFlag47), u.get(kControl46)};
        u.put(kFlags32, 2, 0xFFFF);
        return result;
    };
    CHECK((run(7) == Result{kFlag47, 0x2007}));
    CHECK((run(4) == Result{0, 0xA004}));
    u.put(kControl46, 2, 0x2204);
    CHECK((run(5) == Result{kFlag46, 0xA005}));
    CHECK((run(7) == Result{kFlag47, 0xA007}));  // the flip-flop has kept its level through mode 0
    CHECK((run(8) == Result{0, 0xA008}));
}

TEST(pwm_control_and_pin) {
    Unit u(kF8);
    const auto control = [&](uint32_t value) {
        u.put(kControl46, 2, value);
        return u.get(kControl46);
    };
    CHECK_EQ(control(0x0407), 0x8007u);  // FORCA
    CHECK(u.f8->pwm_pin());
    CHECK_EQ(u.get(kControl46Duplicate, 4), 0x8007'8007u);
    CHECK_EQ(control(0x0007), 0x8007u);
    u.put(kControl46Duplicate, 2, 0x0207);  // FORCB
    CHECK_EQ(u.get(kControl46), 0x0007u);
    CHECK(!u.f8->pwm_pin());
    CHECK_EQ(control(0x0607), 0x0007u);  // both: reset
    CHECK_EQ(control(0x0807), 0x0807u);  // EDPOL inverts the pin
    CHECK(u.f8->pwm_pin());
    CHECK_EQ(control(0x4807), 0x4807u);  // but not a wired-or one
    CHECK(!u.f8->pwm_pin());
    CHECK_EQ(control(0x9107), 0x0007u);  // PIN and reserved bits
    control(0x0407);
    CHECK_EQ(control(0x0000), 0u);
    CHECK(!u.f8->pwm_pin());
    control(0x0200);  // FORCB does nothing outside the output modes
    CHECK_EQ(control(0x0007), 0x8007u);
    u.put(kControl46 + 1, 1, 0x05);  // a byte
    CHECK_EQ(u.get(kControl46), 0x8005u);
}

// ---------------------------------------------------------------------- captures

TEST(capture_modes) {
    Unit u;
    constexpr uint32_t kFlag4 = 1u << 4;
    constexpr uint32_t kFlag16 = 1u << 0;
    u.mios().set_edge_period(0, 100 * u.us, 0);

    u.at(250 * u.us);
    CHECK_EQ(u.mios().edge_count(0), 2u);
    CHECK_EQ(u.get(kData16, 4), 0u);
    CHECK_EQ(u.get(kFlags16), 0u);

    u.put(kControl16, 2, 7);
    u.at(300 * u.us);
    CHECK_EQ(u.get(kData16, 4), 300u);
    CHECK_EQ(u.get(kFlags16), kFlag16);
    u.put(kFlags16, 2, kFlag16);

    // unit A on its own, over a period: the flag from the second edge on
    u.put(kControl16, 2, 6);
    u.put(kControl4, 2, 2);
    u.at(400 * u.us);
    CHECK_EQ(u.get(kData4, 4), 400u);
    CHECK_EQ(u.get(kData16, 4), 300u);
    CHECK_EQ(u.get(kFlags0), 0u);
    u.at(500 * u.us);
    CHECK_EQ(u.get(kData4, 4), 500u);
    CHECK_EQ(u.get(kFlags0), kFlag4);
    CHECK_EQ(u.get(kFlags16), 0u);
    u.put(kFlags0, 2, kFlag4);
    u.put(kControl4, 2, 0x0802);  // the mode is the same: no new start
    u.at(600 * u.us);
    CHECK_EQ(u.get(kFlags0), kFlag4);
    u.put(kFlags0, 2, kFlag4);
    u.put(kControl16, 2, 0);  // also a new one of the pair
    u.put(kControl16, 2, 6);
    u.at(700 * u.us);
    CHECK_EQ(u.get(kFlags0), 0u);

    // every edge
    u.put(kControl4, 2, 3);
    u.at(800 * u.us);
    CHECK_EQ(u.get(kFlags0), kFlag4);

    // not modelled: nothing
    u.put(kFlags0, 2, kFlag4);
    u.put(kControl4, 2, 6);
    u.at(900 * u.us);
    u.put(kControl16, 2, 5);
    u.put(kControl4, 2, 3);
    u.at(1000 * u.us);
    CHECK_EQ(u.get(kData4, 4), 800u);
    CHECK_EQ(u.get(kFlags0), 0u);
    CHECK_EQ(u.mios().edge_count(0), 10u);
}

TEST(stop_freezes_a_capture) {
    Unit u;
    u.put(kControl16, 2, 0x2007);
    u.put(kModule, 2, 0x8000);
    u.mios().set_edge_period(0, 100 * u.us, 0);
    u.at(250 * u.us);
    CHECK_EQ(u.get(kData16, 4), 0u);
    CHECK_EQ(u.count(), 250u);
    u.put(kControl16, 2, 6);
    u.put(kControl4, 2, 0x2003);
    u.at(350 * u.us);
    CHECK_EQ(u.get(kData4, 4), 0u);
    u.put(kModule, 2, 0);
    u.at(400 * u.us);
    CHECK_EQ(u.get(kData4, 4), 400u);
}

// A wheel with a tooth out of place: the intervals follow the pattern, and a revolution takes its time.
TEST(edges_follow_the_wheels_pattern) {
    Unit u;
    u.put(kControl18, 2, 7);
    u.mios().set_edge_pattern(1, {32768, 98304, 65536, 65536});
    u.mios().set_edge_period(1, 100 * u.us, 0);
    std::vector<uint32_t> edges;
    for (uint32_t t = 1; t <= 900; ++t) {
        u.at(t * u.us);
        if (const uint32_t data = u.get(kData18, 4); edges.empty() ? data != 0 : data != edges.back()) {
            edges.push_back(data);
        }
    }
    CHECK(edges == (std::vector<uint32_t>{50, 200, 300, 400, 450, 600, 700, 800, 850}));
    CHECK_EQ(u.mios().edge_period(1), 100 * u.us);
    CHECK_EQ(u.mios().edge_period(0), 0u);
}

// A period from a time that the unit has passed: the edge since then is taken at once with its own count, as on a unit
// that was brought to the time. An edge that the old period gave after it stays.
TEST(edge_period_set_late) {
    Unit late;
    Unit exact;
    for (Unit* u : {&late, &exact}) {
        u->put(kControl16, 2, 7);
        u->mios().set_edge_period(0, 100 * u->us, 0);
    }
    const uint64_t us = late.us;
    // at 220 a fifth of the pitch is turned, and the rest takes 32
    late.at(260 * us);
    late.mios().set_edge_period(0, 40 * us, 220 * us);
    exact.at(220 * us);
    exact.mios().set_edge_period(0, 40 * us, 220 * us);
    exact.at(260 * us);
    for (Unit* u : {&late, &exact}) {
        CHECK_EQ(u->mios().edge_count(0), 3u);
        CHECK_EQ(u->get(kData16, 4), 252u);
        CHECK_EQ(u->mios().next_event(), 292 * us);
    }

    late.at(340 * us);
    CHECK_EQ(late.get(kData16, 4), 332u);
    late.mios().set_edge_period(0, 20 * us, 315 * us);
    CHECK_EQ(late.get(kData16, 4), 332u);
    late.at(355 * us);
    CHECK_EQ(late.mios().edge_count(0), 6u);
    CHECK_EQ(late.get(kData16, 4), 352u);
}

// The same with the counter written in between, in two halves at one time.
TEST(late_edge_has_the_count_of_its_time) {
    for (const bool in_halves : {false, true}) {
        Unit u;
        u.put(kControl16, 2, 7);
        u.mios().set_edge_period(0, 100 * u.us, 0);
        u.at(255 * u.us);
        if (in_halves) {
            u.put(kCount + 2, 2, 0x1000);
            u.put(kCount, 2, 0);
        } else {
            u.put(kCount, 4, 0x1000);
        }
        u.at(260 * u.us);
        u.mios().set_edge_period(0, 40 * u.us, 220 * u.us);
        CHECK_EQ(u.get(kData16, 4), 252u);
        u.at(292 * u.us);
        CHECK_EQ(u.get(kData16, 4), 0x1000u + 37);
    }
}

// The wheel keeps its place while it stands, also where its last edge would lie before the start of time.
TEST(wheel_slows_and_stands) {
    Unit u;
    u.put(kControl16, 2, 7);
    u.mios().set_edge_period(0, 100 * u.us, 0);
    u.mios().set_edge_period(0, 1000 * u.us, 50 * u.us);  // half a pitch is left
    CHECK_EQ(u.mios().next_event(), 550 * u.us);
    u.mios().set_edge_period(0, 10'000 * u.us, 300 * u.us);  // a quarter
    CHECK_EQ(u.mios().next_event(), 2800 * u.us);
    u.mios().set_edge_period(0, 0, 1550 * u.us);  // an eighth
    u.at(60'000 * u.us);
    CHECK_EQ(u.mios().edge_count(0), 0u);
    u.mios().set_edge_period(0, 800 * u.us, 60'000 * u.us);
    u.at(60'100 * u.us - 1);
    CHECK_EQ(u.mios().edge_count(0), 0u);
    u.at(60'100 * u.us);
    CHECK_EQ(u.mios().edge_count(0), 1u);
    CHECK_EQ(u.get(kData16, 4), 60'100u);
}

// A wheel that slows evenly from 100 to 300 us a pitch in 3 ms, its period set every 10 us: each interval is the pitch
// over the speed along it, within a count.
TEST(edge_interval_is_the_pitch_over_the_speed) {
    Unit u;
    u.put(kControl16, 2, 7);
    const auto speed = [](double t) { return 1.0 / 100 + (1.0 / 300 - 1.0 / 100) * t / 3000; };
    const auto turned = [&](double t) { return t * (speed(0) + speed(t)) / 2; };
    std::vector<double> expected;
    std::vector<double> captured;
    for (uint32_t t = 0; t < 2990; t += 10) {
        u.mios().set_edge_period(0, uint64_t(std::llround(double(u.us) / speed(t + 5.0))), t * u.us);
        for (uint32_t k = t; k < t + 10; ++k) {
            const double before = turned(k);
            const double after = turned(k + 1);
            if (std::floor(after) > std::floor(before)) {
                expected.push_back(k + (std::floor(after) - before) / (after - before));
            }
        }
        u.at((t + 10) * u.us);
        if (u.mios().edge_count(0) > captured.size()) {
            captured.push_back(u.get(kData16, 4));
        }
    }
    CHECK_EQ(captured.size(), expected.size());
    CHECK(captured.size() >= 15);
    for (size_t k = 1; k < std::min(captured.size(), expected.size()); ++k) {
        CHECK(std::abs((captured[k] - captured[k - 1]) - (expected[k] - expected[k - 1])) <= 1.5);
    }
}

// ---------------------------------------------------------------------- flags and accesses

TEST(flags_raise_their_sources) {
    Unit u(kF8);
    u.start_counters(kD8, TimerBench::kMicrosecond);
    for (int source = 0; source < Intc::kSources; ++source) {
        CHECK_EQ(u.f8->irq_line(source) != nullptr, source >= 25 && source <= 35);
        CHECK_EQ(u.d8->irq_line(source) != nullptr, source >= 40 && source <= 50);
    }
    const auto sources = [&] {
        std::vector<int> on;
        for (int source = 0; source < Intc::kSources; ++source) {
            if (u.intc->line(source)) {
                on.push_back(source);
            }
        }
        return on;
    };
    using Sources = std::vector<int>;
    u.write(kD8 + kFlags32 + kEnable, 2, 0xFFFF);
    u.put(kCompare34, 4, 20);
    u.at(20 * u.us);
    CHECK(sources().empty());
    u.put(kFlags32 + kEnable, 2, 0xFFFF);  // what is pending already too
    CHECK(sources() == Sources{30});
    u.put(kFlags32, 2, kFlag34);
    u.put(kCompare32, 4, 30);
    u.put(kCount44, 2, 0xFFF0);
    u.at(40 * u.us);
    CHECK(sources() == (Sources{29, 33}));
    u.put(kFlags32, 2, 0xFFFF);
    CHECK(sources().empty());

    for (const auto& [mode, source] : {std::pair{5u, 34}, std::pair{7u, 35}}) {
        u.put(kCount44, 2, 0);
        u.put(kControl46, 2, mode);
        u.put(kCompare46, 2, 20);
        u.at(u.machine.now() + 30 * u.us);
        CHECK(sources() == Sources{source});
        u.put(kFlags32, 2, 0xFFFF);
    }
    u.write(kD8 + kControl46, 2, 7);
    u.write(kD8 + kCompare46, 2, u.read(kD8 + kCount44, 2) + 5);
    u.at(u.machine.now() + 10 * u.us);
    CHECK(sources() == Sources{50});

    u.write(kD8 + kFlags32, 2, 0xFFFF);
    u.write(kD8 + kFlags16 + kEnable, 2, 0xFFFF);
    u.write(kD8 + kControl16, 2, 7);
    u.write(kD8 + kControl18, 2, 7);
    u.d8->set_edge_period(0, 10 * u.us, u.machine.now());
    u.d8->set_edge_period(1, 10 * u.us, u.machine.now());
    u.at(u.machine.now() + 10 * u.us);
    CHECK(sources() == (Sources{40, 41}));
}

// A 1 clears its flag, in the bytes that are written.
TEST(flag_registers_by_width) {
    Unit u;
    u.put(kCompare32, 4, 10);
    u.put(kCompare34, 4, 20);
    u.at(30 * u.us);
    CHECK_EQ(u.get(kFlags32), kFlag32 | kFlag34);
    u.put(kFlags32 + kEnable, 4, 0x0004'FFFF);  // what is pending is read-only
    CHECK_EQ(u.get(kFlags32 + kEnable, 4), 0x0004'0004u);
    CHECK(u.intc->line(45));

    u.put(kFlags32, 4, 0x0000'0005);  // the low half is no register
    u.put(kFlags32, 1, 0x05);
    CHECK_EQ(u.get(kFlags32), kFlag32 | kFlag34);
    u.put(kFlags32, 4, 0x0001'0000);
    CHECK_EQ(u.get(kFlags32), kFlag34);
    u.put(kFlags32 + 1, 1, 0x04);
    CHECK_EQ(u.get(kFlags32), 0u);
    CHECK(!u.intc->line(45));
    u.put(kFlags32 + kEnable, 1, 0x80);
    CHECK_EQ(u.get(kFlags32 + kEnable), 0x8004u);
    CHECK_EQ(u.bad(), 0u);
}

// A word is two halfwords (measured), and a write of the 16-bit counter's leaves the count in the latch.
TEST(word_accesses) {
    TimerBench b;
    b.write(kD8 + kCount44, 2, 0x1111);
    b.write(kD8 + kLatch44, 2, 0x5A5A);
    CHECK_EQ(b.read(kD8 + kCount44, 4), 0x1111'5A5Au);
    b.write(kD8 + kCount44, 4, 0xA1B2'C3D4);
    CHECK_EQ(b.read(kD8 + kCount44, 4), 0xA1B2'A1B2u);
    b.write(kD8 + kCompare46, 4, 0xA1B2'C3D4);
    CHECK_EQ(b.read(kD8 + kCompare46, 2), 0xA1B2u);
    CHECK_EQ(b.read(kD8 + kB46, 2), 0xC3D4u);
    CHECK_EQ(b.read(kD8 + kCompare46, 4), 0xA1B2'C3D4u);
    CHECK_EQ(b.read(kD8 + kB46 + 1, 1), 0xD4u);
    CHECK_EQ(b.bad(), 0u);

    b.write(kD8 + 0x400, 2, 0xFFFF);
    CHECK_EQ(b.read(kD8 + 0x400, 2), 0u);
    CHECK_EQ(b.read(kD8 + 0xF000, 1), 0u);
    CHECK_EQ(b.bad(mcore::BadAccessKind::BeyondRegisters), 3u);
}

// What is only stored, or not modelled, is told once.
TEST(model_gaps) {
    LogCapture log;
    TimerBench b;
    const auto told = [&](uint32_t offset, uint32_t value, const char* part) {
        b.write(kD8 + offset, 2, value);
        const bool first = log.take().find(part) != std::string::npos;
        b.write(kF8 + offset, 2, value);
        return first && log.take().empty();
    };
    b.start_counters(kD8, 1);
    b.write(kD8 + kControl16, 2, 7);
    b.write(kD8 + 0x228, 2, 0);  // no change
    CHECK(log.take().empty());

    CHECK(told(0x228, 5, "+0x228 written"));
    CHECK(told(kModule, 0x0080, "SUPV"));
    CHECK(told(kControl44High, 0x0200, "CLS 1"));
    CHECK(told(kControl44High, 0x0800, "EDGN"));
    CHECK(told(0x06E, 7, "no input"));
    CHECK(told(0x0C6, 0x0008, "not all of these bits"));
    CHECK(told(kControl46, 0x0008, "mode 8"));
    CHECK(told(kControl46, 0x0027, "BSL 1"));

    b.d8->set_edge_period(0, 10 * b.us, 0);
    const auto edge_tells = [&](uint32_t pair, uint32_t single, const char* part) {
        b.write(kD8 + kControl16, 2, pair);
        b.write(kD8 + kControl4, 2, single);
        b.at(b.machine.now() + 10 * b.us);
        return log.take().find(part) != std::string::npos;
    };
    CHECK(edge_tells(0x1007, 0, "bit 12"));
    CHECK(edge_tells(0x0047, 0, "BSL 2"));
    CHECK(edge_tells(6, 6, "mode 6 is not modelled"));
    model_gap::reset_all();
    CHECK(edge_tells(3, 3, "mode 3 of the pair"));
}

// A unit that takes another's snapshot goes on as it does.
TEST(timer_snapshot) {
    Unit u;
    u.put(kFlags32 + kEnable, 2, 0xFFFF);
    u.put(kCompare32, 4, 0x1005);
    u.put(kControl46, 2, 5);
    u.put(kCompare46, 2, 400);
    u.put(kControl16, 2, 6);
    u.put(kControl4, 2, 2);
    u.mios().set_edge_period(0, 100 * u.us, 0);
    u.mios().set_edge_period(1, 100 * u.us, 0);
    u.mios().set_edge_period(1, 0, 75 * u.us);
    u.at(150 * u.us);  // the first edge of a period
    std::vector<uint8_t> saved_early;
    u.d8->save(saved_early);
    u.at(255 * u.us);
    u.put(kCount, 4, 0x1000);
    u.put(kLatch44, 2, 0x8000);
    std::vector<uint8_t> saved;
    u.d8->save(saved);

    TimerBench b;
    b.at(255 * b.us);
    const uint8_t* in = saved.data();
    b.d8->load(in);
    CHECK(in == saved.data() + saved.size());
    CHECK_EQ(b.d8->next_event(), u.d8->next_event());
    for (TimerBench* t : {static_cast<TimerBench*>(&u), &b}) {
        t->d8->set_edge_period(0, 30 * t->us, 210 * t->us);  // an edge before the counter's write
    }
    for (const uint64_t t : {260u, 300u, 400u, 70'000u}) {
        u.at(t * u.us);
        b.at(t * b.us);
        std::vector<uint8_t> one;
        std::vector<uint8_t> other;
        u.d8->save(one);
        b.d8->save(other);
        CHECK(one == other);
        CHECK_EQ(u.intc->line(49), b.intc->line(49));
    }
    CHECK(b.intc->line(44) && b.intc->line(49));

    TimerBench early;
    early.at(150 * early.us);
    in = saved_early.data();
    early.d8->load(in);
    early.d8->set_edge_period(1, 100 * early.us, 150 * early.us);
    CHECK_EQ(early.d8->next_event(), 175 * early.us);
    early.at(200 * early.us);
    CHECK_EQ(early.read(kD8 + kFlags0, 2), 1u << 4);
}
