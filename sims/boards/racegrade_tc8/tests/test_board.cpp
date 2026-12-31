// The board without the vendor's firmware: the analog front end, the signals, the settings, and a small program that
// reads an input and sends it.
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "common/files.h"
#include "mctest/test.h"
#include "racegrade_tc8/top/spec.h"

using namespace sim;
using namespace sim::racegrade_tc8;

namespace {

bool near(double a, double b, double within) {
    return std::abs(a - b) <= within;
}

struct World final : common::CanNode {
    std::vector<common::CanFrame> got;
    bool receive(const common::CanFrame& frame, const common::CanNode&, uint64_t) override {
        got.push_back(frame);
        return true;
    }
};

std::vector<uint8_t> image_with(uint16_t address, std::initializer_list<uint8_t> code) {
    std::vector<uint8_t> image(0x8000, 0xFF);
    std::ranges::copy(code, image.begin() + (address - 0x8000));
    image[0x7FFE] = uint8_t(address >> 8);
    image[0x7FFF] = uint8_t(address & 0xFF);
    return image;
}

std::string temporary(const std::string& name) {
    return (std::filesystem::temp_directory_path() / ("racegrade_tc8_test_" + std::to_string(::getpid()) + "_" + name)).string();
}

void write_file(const std::string& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}

}  // namespace

TEST(type_k_reference_values) {
    // NIST Monograph 175, table for type K
    CHECK(near(type_k_millivolts(0), 0.000, 0.001));
    CHECK(near(type_k_millivolts(25), 1.000, 0.001));
    CHECK(near(type_k_millivolts(100), 4.096, 0.001));
    CHECK(near(type_k_millivolts(500), 20.644, 0.001));
    CHECK(near(type_k_millivolts(1000), 41.276, 0.001));
    CHECK(near(type_k_millivolts(1372), 54.886, 0.001));
}

TEST(what_the_pins_see) {
    Tc8 tc8;
    tc8.inputs->celsius[2] = 500;
    CHECK(near(tc8.inputs->pin_volts(2), 1.97, 0.01));
    tc8.inputs->celsius[2] = -100;
    CHECK_EQ(tc8.inputs->pin_volts(2), 0.0);
    tc8.inputs->open[2] = true;
    CHECK_EQ(tc8.inputs->pin_volts(2), kAmplifierTop);
    tc8.inputs->supply = 11;
    CHECK(near(tc8.inputs->pin_volts(kSupply), 1.0, 1e-9));
    tc8.inputs->supply = 1000;
    CHECK_EQ(tc8.inputs->pin_volts(kSupply), kVref);
    tc8.inputs->board_celsius = 25;
    CHECK(near(tc8.inputs->pin_volts(kBoardSensor), 5.0 * 10 / 12.2, 1e-6));
}

TEST(a_program_that_sends_an_input) {
    Tc8 tc8;
    tc8.load_flash(image_with(0xC000, {
        0xCF, 0x40, 0x00,                          // LDS #$4000
        0x18, 0x0B, 0x4F, 0x00, 0x71,              // MOVB #$4F,ATDCTL1: 12 bits
        0x18, 0x0B, 0x88, 0x00, 0x73,              // MOVB #$88,ATDCTL3: right justified, one
        0x18, 0x0B, 0x08, 0x00, 0x75,              // MOVB #8,ATDCTL5: the board sensor
        0x4F, 0x76, 0x80, 0xFC,                    // BRCLR ATDSTAT0,#$80,*
        0x18, 0x0B, 0xC0, 0x01, 0x41,              // MOVB #$C0,CANCTL1: on, bus clock
        0x18, 0x0B, 0x76, 0x01, 0x43,              // MOVB #$76,CANBTR1
        0x79, 0x01, 0x40,                          // CLR CANCTL0
        0x18, 0x0B, 0x01, 0x01, 0x4A,              // MOVB #1,CANTBSEL
        0x18, 0x03, 0x24, 0x60, 0x01, 0x70,        // MOVW #$2460,IDR0: $123
        0x18, 0x04, 0x00, 0x80, 0x01, 0x74,        // MOVW ATDDR0,DSR0
        0x18, 0x0B, 0x02, 0x01, 0x7C,              // MOVB #2,DLR
        0x18, 0x0B, 0x01, 0x01, 0x46,              // MOVB #1,CANTFLG
        0x20, 0xFE}));
    World world;
    tc8.can_bus.attach(world);
    tc8.power_on();
    tc8.inputs->board_celsius = 25;
    tc8.m().run_until(tc8.m().hz() / 100);
    CHECK_EQ(world.got.size(), 1u);
    if (!world.got.empty()) {
        const common::CanFrame& f = world.got[0];
        CHECK_EQ(f.id, 0x123u);
        CHECK_EQ(int(f.len), 2);
        CHECK_EQ(int(f.data[0]) << 8 | f.data[1], 4096 * 10'000 / 12'200);
    }
}

TEST(signals_by_name) {
    const std::string path = temporary("signals.bin");
    write_file(path, image_with(0xC000, {0x20, 0xFE}));
    Tc8Board board({.values = {{"flash", path}}});
    std::filesystem::remove(path);
    std::string error;
    auto signals = common::Signals(board.tc8(), kSignals);
    CHECK_EQ(signals.write("tc[8].c", 300.0).value_or("none"), std::string());
    CHECK_EQ(board.tc8().inputs->celsius[7], 300.0);
    CHECK_EQ(signals.write("tc[1].open", 1).value_or("none"), std::string());
    CHECK(board.tc8().inputs->open[0]);
    CHECK(!signals.write("tc[1].c", 5000).value_or("").empty());
    CHECK(!signals.write("tc[9].c", 5).has_value());
    CHECK(!signals.write("tc[1].v", 1).value_or("").empty());  // it can only be read
}

TEST(settings_that_make_no_board) {
    const auto refused = [](std::map<std::string, std::string> values) {
        try {
            Tc8Board board({.values = std::move(values)});
        } catch (const std::runtime_error&) {
            return true;
        }
        return false;
    };
    CHECK(refused({{"flash", temporary("missing")}}));
    const std::string small = temporary("small.bin");
    const std::string whole = temporary("whole.bin");
    write_file(small, std::vector<uint8_t>(100));
    write_file(whole, image_with(0xC000, {0x20, 0xFE}));
    CHECK(refused({{"flash", small}}));
    CHECK(refused({{"flash", whole}, {"dflash", small}}));
    CHECK(!refused({{"flash", whole}}));
    std::filesystem::remove(small);
    std::filesystem::remove(whole);
}

TEST(the_flash_is_written_at_the_end) {
    const std::string in = temporary("in.bin");
    const std::string out = temporary("out.bin");
    const auto image = image_with(0xC000, {0x20, 0xFE});
    write_file(in, image);
    {
        Tc8Board board({.values = {{"flash", in}, {"flash-out", out}}});
        board.finish();
    }
    CHECK(common::read_file(out) == image);
    Tc8Board nowhere({.values = {{"flash", in}, {"flash-out", "/nonexistent/x"}}});
    bool threw = false;
    try {
        nowhere.finish();
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    std::filesystem::remove(in);
    std::filesystem::remove(out);
}
