// The timer against the clock, and the converter: codes, times, flags, sequences, compare.
#include <array>

#include "bench.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::mc9s12p;

namespace {

constexpr uint16_t kAtd = 0x0070;

struct AtdBench : Bench {
    std::array<double, Atd::kChannels> pins{};
    AtdBench() {
        soc.atd->volts = [this](size_t channel) { return pins[channel]; };
        fast();
        w(kAtd + 1, 0x4F);  // 12 bits
        w(kAtd + 3, 0x88);  // right justified, one conversion
        w(kAtd + 4, 0xE1);  // 24 clocks of sampling, 8 MHz
    }
};

}  // namespace

TEST(codes_of_the_manuals_table) {
    // table 9-9, a reference of 5.12 V
    const auto code = [](double v, int bits) { return int(atd_code(v, 5.12, bits)); };
    CHECK_EQ(code(5.120, 12), 4095);
    CHECK_EQ(code(0.022, 12), 17);
    CHECK_EQ(code(0.020, 12), 16);
    CHECK_EQ(code(0.012, 12), 9);
    CHECK_EQ(code(0.003, 12), 2);
    CHECK_EQ(code(5.120, 10), 1023);
    CHECK_EQ(code(0.022, 10), 4);
    CHECK_EQ(code(0.018, 10), 4);
    CHECK_EQ(code(0.012, 10), 2);
    CHECK_EQ(code(0.010, 8), 1);
    CHECK_EQ(code(0.008, 8), 0);
    CHECK_EQ(code(-1.0, 12), 0);
    CHECK_EQ(code(99.0, 8), 255);
}

TEST(a_conversion_takes_its_time) {
    AtdBench b;
    b.pins[3] = 2.5;
    b.w(kAtd + 5, 3);
    b.run_us(4.9);  // (24 + 16) clocks of 8 MHz are 5 us
    CHECK_EQ(b.r(kAtd + 6) & 0x80, 0);
    b.run_us(0.3);
    CHECK_EQ(b.r(kAtd + 6) & 0x80, 0x80);
    CHECK_EQ(int(b.r16(kAtd + 0x0A)), 1);
    CHECK_EQ(int(b.r16(kAtd + 0x10)), 2048);
    CHECK_EQ(b.r(kAtd + 6) & 0x80, 0x80);  // without AFFC reading changes nothing
}

TEST(fast_flag_clearing) {
    AtdBench b;
    b.w(kAtd + 2, 0x40);
    b.w(kAtd + 5, 0);
    b.run_us(6);
    CHECK_EQ(b.r(kAtd + 6) & 0x80, 0x80);
    b.r16(kAtd + 0x10);
    CHECK_EQ(b.r(kAtd + 6) & 0x80, 0);
    CHECK_EQ(int(b.r16(kAtd + 0x0A)), 0);
}

TEST(a_sequence_over_several_channels_wraps) {
    AtdBench b;
    for (size_t k = 0; k < b.pins.size(); k++) {
        b.pins[k] = double(k) * 0.625;
    }
    b.w(kAtd + 0, 0x02);  // back to AN0 after AN2
    b.w(kAtd + 3, 0xA0);  // four conversions
    b.w(kAtd + 5, 0x11);  // several channels from AN1
    b.run_us(21);
    CHECK_EQ(b.r(kAtd + 6) & 0x80, 0x80);
    const int step = 512;
    CHECK_EQ(int(b.r16(kAtd + 0x10)), step);
    CHECK_EQ(int(b.r16(kAtd + 0x12)), 2 * step);
    CHECK_EQ(int(b.r16(kAtd + 0x14)), 0);
    CHECK_EQ(int(b.r16(kAtd + 0x16)), step);
}

TEST(left_justified_eight_bits) {
    AtdBench b;
    b.pins[0] = 2.5;
    b.w(kAtd + 1, 0x0F);
    b.w(kAtd + 3, 0x08);
    b.w(kAtd + 5, 0);
    b.run_us(6);
    CHECK_EQ(int(b.r16(kAtd + 0x10)), 0x0800);
}

TEST(continuous_conversion_overruns_an_unread_result) {
    AtdBench b;
    b.w(kAtd + 5, 0x20);
    b.run_us(6);
    CHECK_EQ(b.r(kAtd + 6) & 0x10, 0);
    b.run_us(6);
    CHECK_EQ(b.r(kAtd + 6) & 0x10, 0x10);
    b.w(kAtd + 4, 0xE1);  // a write to a control register aborts it
    const uint64_t done = b.soc.atd->conversions();
    b.run_us(100);
    CHECK_EQ(b.soc.atd->conversions(), done);
}

TEST(automatic_compare) {
    AtdBench b;
    b.pins[0] = 2.0;
    b.w16(kAtd + 0x08, 1);
    b.w16(kAtd + 0x0E, 1);  // higher than
    b.w16(kAtd + 0x10, 2000);
    b.w(kAtd + 5, 0);
    b.run_us(6);
    CHECK_EQ(int(b.r16(kAtd + 0x0A)), 0);
    CHECK_EQ(int(b.r16(kAtd + 0x10)), 2000);  // the result is lost
    b.pins[0] = 3.0;
    b.w(kAtd + 5, 0);
    b.run_us(6);
    CHECK_EQ(int(b.r16(kAtd + 0x0A)), 1);
}

TEST(a_channel_that_is_not_there_is_the_last_one) {
    AtdBench b;
    b.pins[9] = 5.0;
    b.w(kAtd + 5, 0x0F);
    b.run_us(6);
    CHECK_EQ(int(b.r16(kAtd + 0x10)), 4095);
}

TEST(the_counter_is_reset_by_channel_7) {
    Bench b;
    b.fast();
    b.w(0x0040, 0x81);
    b.w16(0x0050, 999);
    b.w16(0x005E, 999);
    b.w(0x004D, 0x08);
    b.w(0x0046, 0x80);
    // 1000 counts of 31.25 ns
    int matches = 0;
    for (int k = 0; k < 100; k++) {
        b.run_us(31.25);
        if ((b.r(0x004E) & 1) != 0) {
            matches++;
            b.w(0x004E, 0x81);
        }
        CHECK(b.r16(0x0044) <= 999);
    }
    CHECK(matches >= 99);
    CHECK_EQ(int(b.r(0x004F)), 0);  // that is no overflow
}

TEST(the_free_running_counter_overflows) {
    Bench b;
    b.fast();
    b.w(0x0046, 0x88);  // precise prescaler
    b.w(0x006E, 31);    // 1 MHz
    b.run_us(65'000);
    CHECK_EQ(int(b.r(0x004F)), 0);
    b.run_us(600);
    CHECK_EQ(int(b.r(0x004F)), 0x80);
    CHECK(b.r16(0x0044) < 100);
    b.w(0x004F, 0x80);
    CHECK_EQ(int(b.r(0x004F)), 0);
}

TEST(a_compare_value_above_channel_7_never_matches) {
    Bench b;
    b.fast();
    b.w(0x0040, 0x81);
    b.w16(0x0050, 2000);
    b.w16(0x005E, 1000);
    b.w(0x004D, 0x08);
    b.w(0x0046, 0x80);
    b.run_us(1000);
    CHECK_EQ(int(b.r(0x004E)), 0x80);
}

TEST(channel_7_at_zero_holds_the_counter) {
    Bench b;
    b.w(0x0040, 0x80);
    b.w(0x004D, 0x08);
    b.w(0x0046, 0x80);
    b.run_us(100);
    CHECK_EQ(int(b.r16(0x0044)), 0);
}

TEST(input_capture) {
    Bench b;
    b.fast();
    b.w(0x004B, 0x01);  // channel 0, rising
    b.w(0x0046, 0x90);  // fast flag clearing
    b.run_us(10);
    b.soc.tim->set_input(0, true);
    b.run_us(10);
    b.soc.tim->set_input(0, false);
    CHECK_EQ(int(b.r(0x004E)), 1);
    const int captured = b.r16(0x0050);
    CHECK(captured >= 318 && captured <= 325);
    CHECK_EQ(int(b.r(0x004E)), 0);
}
