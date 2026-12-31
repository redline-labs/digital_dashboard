// The clock unit: bus clocks and lock, protection, the real-time interrupt, the watchdog, the reset flags.
#include "bench.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::mc9s12p;

namespace {
constexpr uint8_t kLock = 0x08;
}

TEST(the_bus_out_of_reset_and_after_lock) {
    Bench b;
    CHECK_EQ(b.soc.m.bus_hz(), 8'000'000u);
    CHECK_EQ(b.r(0x0037) & kLock, 0);
    b.w(0x0036, 0);
    CHECK_EQ(b.soc.m.bus_hz(), 8'000'000u);  // a quarter of the VCO until it has locked
    b.run_us(405);
    CHECK_EQ(b.r(0x0037) & kLock, 0);
    b.run_us(2);
    CHECK_EQ(b.r(0x0037) & kLock, kLock);
    CHECK_EQ(b.soc.m.bus_hz(), 32'000'000u);
}

TEST(clock_registers_are_protected) {
    Bench b;
    b.fast();
    b.w(0x0034, 0x4F);
    CHECK_EQ(int(b.r(0x0034)), 0x5F);
    b.w(0x02FB, 0x25);
    b.w(0x0034, 0x4F);
    CHECK_EQ(int(b.r(0x0034)), 0x5F);
    b.w(0x02FB, 0x26);
    b.w(0x0034, 0x4F);  // 2 * 16 MHz
    CHECK_EQ(b.r(0x0037) & kLock, 0);
    CHECK_EQ(b.soc.m.bus_hz(), 4'000'000u);
    b.run_us(410);
    CHECK_EQ(b.soc.m.bus_hz(), 16'000'000u);
    CHECK_EQ(b.r(0x0037) & 0x10, 0x10);  // LOCKIF
}

TEST(no_crystal_to_run_from) {
    Bench b;
    b.w(0x02FB, 0x26);
    b.w(0x0039, 0x00);
    CHECK_EQ(int(b.r(0x0039)), 0x80);
    b.w(0x02FA, 0x80);
    b.run_us(1000);
    CHECK_EQ(b.r(0x0037) & 1, 0);
}

TEST(real_time_interrupt_periods) {
    Bench b;
    b.fast();
    b.w(0x003B, 0x80);  // decimal, 1 x 10^3 cycles of 1 MHz
    b.run_us(999);
    CHECK_EQ(b.r(0x0037) & 0x80, 0);
    b.run_us(2);
    CHECK_EQ(b.r(0x0037) & 0x80, 0x80);
    b.w(0x0037, 0x80);
    CHECK_EQ(b.r(0x0037) & 0x80, 0);
    b.w(0x003B, 0x12);  // 3 x 2^10
    b.run_us(3071);
    CHECK_EQ(b.r(0x0037) & 0x80, 0);
    b.run_us(2);
    CHECK_EQ(b.r(0x0037) & 0x80, 0x80);
    b.w(0x003B, 0x00);
    b.w(0x0037, 0x80);
    b.run_us(200'000);
    CHECK_EQ(b.r(0x0037) & 0x80, 0);
}

TEST(an_erased_option_byte_leaves_the_watchdog_off) {
    Bench b;
    CHECK(!b.soc.cpmu->watchdog_running());
    b.run_us(20'000'000);
    CHECK_EQ(b.soc.m.reset_count(), 1u);
}

TEST(the_option_byte_starts_the_watchdog) {
    Bench b;
    b.at(0xFF0E, {0xFE});  // CR = 001: 2^14 cycles
    b.start();
    CHECK(b.soc.cpmu->watchdog_running());
    CHECK_EQ(int(b.r(0x003C)), 0x01);
    const uint64_t resets = b.soc.m.reset_count();
    b.run_us(16'380);
    CHECK_EQ(b.soc.m.reset_count(), resets);
    b.run_us(10);
    CHECK_EQ(b.soc.m.reset_count(), resets + 1);
    CHECK(b.soc.m.last_reset() == hcs12::ResetCause::Cop);
}

TEST(feeding_the_watchdog) {
    Bench b;
    b.w(0x003C, 0x01);
    const uint64_t resets = b.soc.m.reset_count();
    for (int k = 0; k < 5; k++) {
        b.run_us(10'000);
        b.w(0x003F, 0x55);
        b.w(0x003F, 0xAA);
    }
    CHECK_EQ(b.soc.m.reset_count(), resets);
    // $AA alone does not restart it
    b.run_us(10'000);
    b.w(0x003F, 0xAA);
    b.run_us(7'000);
    CHECK_EQ(b.soc.m.reset_count(), resets + 1);
}

TEST(a_wrong_watchdog_value_resets) {
    Bench b;
    b.w(0x003F, 0x12);  // it is off: nothing
    b.run_us(10);
    CHECK_EQ(b.soc.m.reset_count(), 1u);
    b.w(0x003C, 0x07);
    b.w(0x003F, 0x12);
    b.run_us(10);
    CHECK_EQ(b.soc.m.reset_count(), 2u);
}

TEST(a_window_watchdog_fed_too_early_resets) {
    Bench b;
    b.w(0x003C, 0x81);
    b.run_us(12'000);
    b.w(0x003F, 0x55);
    b.run_us(10);
    CHECK_EQ(b.soc.m.reset_count(), 2u);
    b.w(0x003C, 0x81);
    b.run_us(12'400);
    b.w(0x003F, 0x55);
    b.w(0x003F, 0xAA);
    b.run_us(10);
    CHECK_EQ(b.soc.m.reset_count(), 2u);
}

TEST(the_watchdog_is_set_once) {
    Bench b;
    b.w(0x003C, 0x07);
    b.w(0x003C, 0x01);
    CHECK_EQ(int(b.r(0x003C)), 0x07);
}

TEST(reset_flags_say_why) {
    Bench b;
    CHECK_EQ(b.r(0x0037) & 0x64, 0x60);
    b.w(0x0037, 0x60);
    CHECK_EQ(b.r(0x0037) & 0x64, 0);
    b.w(0x2000, 1);  // nothing is there
    b.run_us(10);
    CHECK(b.soc.m.last_reset() == hcs12::ResetCause::IllegalAddress);
    CHECK_EQ(b.r(0x0037) & 0x64, 0x04);
}
