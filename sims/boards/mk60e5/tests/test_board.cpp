// The board as the host takes it: its settings, its signals, the debugger's reset and what it writes at the end. The
// program does nothing; no image of a unit is needed.
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "common/files.h"
#include "ecu_bench.h"
#include "mctest/test.h"
#include "mk60e5/board/eeprom_image.h"
#include "mk60e5/top/spec.h"

using namespace sim;
using namespace sim::mk60e5;
using namespace sim::mk60e5::test;

namespace {

// A file of this test's, gone with it.
class TemporaryFile {
   public:
    explicit TemporaryFile(const std::string& name, const std::vector<uint8_t>& bytes = {})
        : path_((std::filesystem::temp_directory_path() / std::to_string(::getpid())).string() + "_mk60e5_" + name) {
        std::ofstream out(path_, std::ios::binary);
        std::ranges::copy(bytes, std::ostreambuf_iterator<char>(out));
    }
    ~TemporaryFile() {
        std::error_code ignored;
        std::filesystem::remove(path_, ignored);
    }
    TemporaryFile(const TemporaryFile&) = delete;
    TemporaryFile& operator=(const TemporaryFile&) = delete;
    const std::string& path() const {
        return path_;
    }

   private:
    std::string path_;
};

// All of a flash, as it is read off a unit.
std::vector<uint8_t> whole_flash(uint32_t table) {
    std::vector<uint8_t> flash = idle_images(table).flash;
    flash.resize(map::kFlashSize, 0xFF);
    return flash;
}

std::string refusal(std::map<std::string, std::string> values) {
    try {
        Mk60e5Board board({.values = std::move(values)});
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "";
}

void run_ms(Mk60e5Board& board, double ms) {
    mcore::Machine& m = board.unit().ecu.machine();
    m.run_until(m.now() + uint64_t(ms * double(m.cfg.tick_hz) / 1000));
}

}  // namespace

TEST(a_raw_image_with_and_without_a_boot_loader) {
    const TemporaryFile application("application.bin", whole_flash(Ecu::kApplication));
    Mk60e5Board without({.values = {{"image", application.path()}}});
    CHECK_EQ(without.target().pc(), uint64_t{Ecu::kApplication + 0x200});
    const TemporaryFile loader("loader.bin", whole_flash(0));
    Mk60e5Board with({.values = {{"image", loader.path()}}});
    CHECK_EQ(with.target().pc(), 0x200u);
}

TEST(settings_that_make_no_board) {
    const TemporaryFile image("image.bin", whole_flash(Ecu::kApplication));
    const TemporaryFile small("small.bin", std::vector<uint8_t>(100));
    CHECK_EQ(refusal({{"image", image.path()}}), "");
    CHECK(refusal({{"image", small.path() + ".missing"}}).contains("missing"));
    CHECK(refusal({{"image", small.path()}}).contains("not a programming file"));
    CHECK(refusal({{"image", image.path()}, {"eeprom", small.path()}}).contains("2048 bytes"));
    for (const char* speed : {"fast", "-1", "301", "50km/h", "nan"}) {
        mctest::check(refusal({{"image", image.path()}, {"speed", speed}}).contains("speed"), speed);
    }
    CHECK(refusal({{"image", image.path()}, {"without", "dme,radio"}}).contains("'radio'"));
}

TEST(the_speed_and_the_silent_ecus_are_as_set) {
    const TemporaryFile image("image.bin", whole_flash(Ecu::kApplication));
    Mk60e5Board some({.values = {{"image", image.path()}, {"speed", "80"}, {"without", "dme,cas"}}});
    CHECK(std::abs(some.unit().car->speed_kmh() - 80) < 1e-9);
    CHECK(!some.unit().car->sending(Neighbour::Dme));
    CHECK(!some.unit().car->sending(Neighbour::Cas));
    CHECK(some.unit().car->sending(Neighbour::Gearbox));
    Mk60e5Board none({.values = {{"image", image.path()}, {"without", "all"}}});
    run_ms(none, 100);
    CHECK_EQ(none.unit().car->frames_sent(), 0u);
}

TEST(signals_by_name) {
    const TemporaryFile image("image.bin", whole_flash(Ecu::kApplication));
    Mk60e5Board board({.values = {{"image", image.path()}, {"speed", "50"}}});
    auto signals = common::Signals(board.unit(), kSignals);
    const auto set = [&signals](const std::string& name, double value) {
        return signals.write(name, value).value_or("no such signal");
    };
    CHECK_EQ(set("driver.brake", 0.5), "");
    CHECK_EQ(set("driver.dsc_button", 1), "");
    CHECK_EQ(set("road.friction.rl", 0.2), "");
    CHECK_EQ(set("send.dme", 0), "");
    const CarInputs& inputs = board.unit().car->inputs;
    CHECK_EQ(inputs.brake_pedal, 0.5);
    CHECK(inputs.dsc_button);
    CHECK_EQ(inputs.friction[Wheel::RL], 0.2);
    CHECK_EQ(inputs.friction[Wheel::RR], 1.0);
    CHECK(!board.unit().car->sending(Neighbour::Dme));
    CHECK(!set("driver.brake", 2).empty());
    CHECK(!set("car.speed", 10).empty());  // it can only be read

    run_ms(board, 500);
    for (const Signal& signal : kSignals) {
        mctest::check(std::isfinite(signal.read(board.unit(), signal.which)), std::string(signal.name));
    }
    const auto value = [&](std::string_view name) {
        const auto row = std::ranges::find(kSignals, name, &Signal::name);
        return row->read(board.unit(), row->which);
    };
    CHECK(value("brake.master.pressure") > 50);
    CHECK(value("car.speed") < 48);
}

TEST(a_reset_is_of_the_unit_and_the_car_drives_on) {
    const TemporaryFile image("image.bin", whole_flash(Ecu::kApplication));
    Mk60e5Board board({.values = {{"image", image.path()}, {"speed", "50"}}});
    run_ms(board, 100);
    board.unit().ecu.machine().mem.write(map::kRam, 4, 0x1234'5678);
    const double speed = board.unit().car->speed_kmh();
    board.target().reset();
    CHECK(std::abs(board.unit().car->speed_kmh() - speed) < 0.01);
    run_ms(board, 50);
    CHECK(board.unit().ecu.machine().powered);
    CHECK(board.unit().ecu.machine().mem.read(map::kRam, 4) != 0x1234'5678u);
    CHECK(board.status()["powered"].get<bool>());
}

TEST(the_eeprom_is_read_and_written_at_the_end) {
    const TemporaryFile image("image.bin", whole_flash(Ecu::kApplication));
    std::vector<uint8_t> cells(Eeprom::kSizeBytes, 0xFF);
    cells[7] = 0x12;
    const TemporaryFile in("in.bin", cells);
    const TemporaryFile out("out.bin");
    Mk60e5Board board({.values = {{"image", image.path()}, {"eeprom", in.path()}, {"eeprom-out", out.path()}}});
    board.unit().ecu.eeprom->set_cell(8, 0x34);
    cells[8] = 0x34;
    board.finish();
    CHECK(common::read_file(out.path()) == cells);

    Mk60e5Board nowhere({.values = {{"image", image.path()}, {"eeprom-out", "/nonexistent/x"}}});
    bool refused = false;
    try {
        nowhere.finish();
    } catch (const std::runtime_error&) {
        refused = true;
    }
    CHECK(refused);
    Mk60e5Board taught({.values = {{"image", image.path()}}});
    CHECK(taught.unit().ecu.eeprom->cells() == taught_eeprom({}));
}
