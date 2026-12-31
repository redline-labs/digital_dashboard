// The flash controller: programming and erasing as the CPU sees it, with their times, and every way a command is refused.
#include <initializer_list>
#include <stdexcept>
#include <vector>

#include "bench.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::mc9s12p;

namespace {

constexpr uint8_t kCcif = 0x80;
constexpr uint8_t kAccerr = 0x20;
constexpr uint8_t kFpviol = 0x10;

struct FlashBench : Bench {
    FlashBench() {
        fast();
        w(0x0100, 0x1F);  // 1 MHz
    }
    // The words into FCCOB from index 0, and the launch.
    uint8_t command(std::initializer_list<uint16_t> words) {
        uint8_t index = 0;
        for (const uint16_t word : words) {
            w(0x0102, index++);
            w16(0x010A, word);
        }
        w(0x0106, kCcif);
        return r(0x0106);
    }
    void clear_errors() {
        w(0x0106, kAccerr | kFpviol);
    }
};

}  // namespace

TEST(programming_a_phrase) {
    FlashBench b;
    CHECK_EQ(int(b.command({0x0603, 0x8010, 0x1122, 0x3344, 0x5566, 0x7788})), 0x08);  // busy
    CHECK_EQ(int(b.r16(0x8010)), 0xFFFF);
    b.run_us(225);
    CHECK_EQ(b.r(0x0106) & kCcif, 0);
    b.run_us(3);
    CHECK_EQ(int(b.r(0x0106)), int(kCcif));
    CHECK_EQ(int(b.r16(0x8010)), 0x1122);
    CHECK_EQ(int(b.r16(0x8016)), 0x7788);
    CHECK_EQ(int(b.soc.flash->pflash()[0x10]), 0x11);
}

TEST(erasing_a_sector) {
    FlashBench b;
    b.command({0x0603, 0x81F8, 0, 0, 0, 0});
    b.run_us(300);
    b.command({0x0603, 0x8200, 0, 0, 0, 0});
    b.run_us(300);
    b.command({0x0A03, 0x8008});
    b.run_us(19'900);
    CHECK_EQ(int(b.r16(0x81F8)), 0);
    b.run_us(300);
    CHECK_EQ(int(b.r16(0x81F8)), 0xFFFF);
    CHECK_EQ(int(b.r16(0x8200)), 0);  // the next sector stays
}

TEST(programming_twice_only_clears_bits_and_says_so) {
    FlashBench b;
    b.command({0x0603, 0x8000, 0xFF00, 0xFFFF, 0xFFFF, 0xFFFF});
    b.run_us(300);
    b.command({0x0603, 0x8000, 0x00FF, 0xFFFF, 0xFFFF, 0xFFFF});
    b.run_us(300);
    CHECK_EQ(int(b.r16(0x8000)), 0);
    CHECK_EQ(b.r(0x0106) & 3, 3);
}

TEST(dflash) {
    FlashBench b;
    b.command({0x1100, 0x4402, 0xBEEF, 0x1234});
    b.run_us(200);
    CHECK_EQ(int(b.r16(0x0402)), 0xBEEF);
    CHECK_EQ(int(b.r16(0x0404)), 0x1234);
    b.command({0x1000, 0x4400, 1});  // the first word is erased
    b.run_us(50);
    CHECK_EQ(b.r(0x0106) & 3, 0);
    b.command({0x1000, 0x4400, 2});
    b.run_us(50);
    CHECK_EQ(b.r(0x0106) & 3, 3);
    b.command({0x1200, 0x4400});
    b.run_us(5100);
    CHECK_EQ(int(b.r16(0x0402)), 0xFFFF);
}

TEST(commands_that_are_refused) {
    FlashBench b;
    const auto refused = [&](std::initializer_list<uint16_t> words) {
        const bool yes = (b.command(words) & (kAccerr | kCcif)) == (kAccerr | kCcif);
        b.clear_errors();
        return yes;
    };
    CHECK(refused({0x0603, 0x8000, 1, 2, 3}));            // a word is missing
    CHECK(refused({0x0603, 0x8004, 1, 2, 3, 4}));         // not a phrase's address
    CHECK(refused({0x0603, 0x7FF8, 1, 2, 3, 4}));         // below this part's flash
    CHECK(refused({0x0600, 0x4400, 1, 2, 3, 4}));         // the D-Flash with the P-Flash's command
    CHECK(refused({0x0A00, 0x8000}));
    CHECK(refused({0x1103, 0x8000, 1}));                  // and the other way round
    CHECK(refused({0x1100, 0x4401, 1}));
    CHECK(refused({0x1100, 0x53FE, 1, 2}));               // past the end
    CHECK(refused({0x1000, 0x4400, 0}));
    CHECK(refused({0x1000, 0x4400, 0xFFFF}));
    CHECK(refused({0xFF00}));
    CHECK(refused({0x0000}));
    CHECK_EQ(int(b.r16(0x8000)), 0xFFFF);
}

TEST(an_error_blocks_the_next_command) {
    FlashBench b;
    b.command({0xFF00});
    b.command({0x0603, 0x8000, 0, 0, 0, 0});
    b.run_us(300);
    CHECK_EQ(int(b.r16(0x8000)), 0xFFFF);
}

TEST(no_clock_no_command) {
    Bench b;
    b.fast();
    b.w(0x010A, 0x0A);
    b.w(0x0106, kCcif);
    CHECK_EQ(b.r(0x0106) & kAccerr, kAccerr);
}

TEST(protection_grows_and_never_shrinks) {
    FlashBench b;
    CHECK_EQ(int(b.r(0x0108)), 0xFF);
    b.w(0x0108, 0xFB);  // the low range, FPLS = 3: 8 KB
    CHECK_EQ(int(b.command({0x0603, 0x9FF8, 0, 0, 0, 0})), int(kCcif | kFpviol));
    b.clear_errors();
    b.w(0x0108, 0xFF);
    CHECK_EQ(int(b.r(0x0108)), 0xFB);
    CHECK_EQ(b.command({0x0603, 0xA000, 0, 0, 0, 0}) & kFpviol, 0);
}

TEST(protection_from_the_configuration_field) {
    Bench b;
    b.at(0xFF0C, {0xDF});  // the high range, FPHS = 3: 16 KB
    b.start();
    b.fast();
    b.w(0x0100, 0x1F);
    b.w(0x010A, 0x0A);
    b.w(0x010B, 0x03);
    b.w(0x0102, 1);
    b.w16(0x010A, 0xC000);
    b.w(0x0106, kCcif);
    CHECK_EQ(b.r(0x0106) & kFpviol, kFpviol);
}

TEST(an_image_of_another_size_is_refused) {
    Bench b;
    bool threw = false;
    try {
        b.soc.flash->load_pflash(std::vector<uint8_t>(100));
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}
