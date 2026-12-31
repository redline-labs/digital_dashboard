// A unit's own firmware against what its maker publishes: the E888 frames as the DBC in the tree decodes them, the
// formats of the specification sheet (RG_SPEC-0024), and the three messages that change its settings, which have to
// survive a power cycle. On every engine the same frames at the same times. Skips without --flash.
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "common/files.h"
#include "dbc_motec_e888_rev1_parser.h"
#include "hcs12/target.h"
#include "images.h"
#include "mctest/test.h"
#include "racegrade_tc8/board/tc8.h"

using namespace sim;
using namespace sim::racegrade_tc8;
using common::CanFrame;

namespace {

struct World final : common::CanNode {
    std::vector<std::pair<uint64_t, CanFrame>> got;
    bool receive(const CanFrame& frame, const common::CanNode&, uint64_t now) override {
        got.emplace_back(now, frame);
        return true;
    }
};

struct Bench {
    Tc8 tc8;
    World world;

    explicit Bench(const std::vector<uint8_t>& flash, hcs12::CpuEngine engine = hcs12::kDefaultCpuEngine) : tc8({.engine = engine}) {
        tc8.can_bus.attach(world);
        tc8.load_flash(flash);
        tc8.power_on();
    }
    void run(double seconds) {
        tc8.m().run_until(tc8.m().now() + uint64_t(seconds * double(tc8.m().hz())));
    }
    void send(uint32_t id, std::initializer_list<uint8_t> data) {
        CanFrame f;
        f.id = id;
        f.len = uint8_t(data.size());
        std::ranges::copy(data, f.data.begin());
        tc8.can_bus.send(world, f, tc8.m().now());
    }
    // The maker's three messages, with time to take each.
    void program(uint8_t format, uint8_t rate, uint32_t id) {
        send(0x008, {0x01, 'R', 'G', 'T', 'C', '8', 0x05, 0x00});
        run(0.1);
        send(0x008, {0x02, 'M', 'S', 'G', 'F', 'T', format, rate});
        run(0.1);
        send(0x008, {0x03, 'C', 'A', 'N', 'I', 'D', uint8_t(id >> 8), uint8_t(id)});
        run(1.0);
    }
    std::map<uint32_t, std::vector<CanFrame>> by_id() const {
        std::map<uint32_t, std::vector<CanFrame>> out;
        for (const auto& [t, f] : world.got) {
            out[f.id].push_back(f);
        }
        return out;
    }
};

// Empty, and the test counted as skipped, without --flash.
std::vector<uint8_t> image_or_skip() {
    const std::string& path = test::kFlash.value();
    if (path.empty()) {
        mctest::skip("no --flash");
        return {};
    }
    return common::read_file(path);
}

int word(const CanFrame& f, size_t at) {
    return int16_t(uint16_t(f.data[at] << 8 | f.data[at + 1]));
}

}  // namespace

TEST(e888_frames_say_what_is_on_the_inputs) {
    const std::vector<uint8_t> image = image_or_skip();
    if (image.empty()) {
        return;
    }
    Bench b(image);
    const std::array<double, kThermocouples> set{25, 150, 275, 400, 525, 650, 800, 950};
    b.tc8.inputs->celsius = set;
    b.tc8.inputs->supply = 12.5;
    b.tc8.inputs->board_celsius = 45;
    b.run(1.0);

    dbc_motec_e888_rev1::Inputs_t inputs;
    dbc_motec_e888_rev1::Diagnostics_t diagnostics;
    dbc_motec_e888_rev1::dbc_motec_e888_rev1_parser parser;
    parser.on_Inputs([&](const auto& m) { inputs = m; });
    parser.on_Diagnostics([&](const auto& m) { diagnostics = m; });
    for (const auto& [t, f] : b.world.got) {
        CHECK(!f.isExtended);
        parser.handle_can_frame(f.id, std::span<const uint8_t>(f.data.data(), f.len));
    }
    const std::array<double, kThermocouples> read{double(inputs.TC1), double(inputs.TC2), double(inputs.TC3), double(inputs.TC4),
                                                  double(inputs.TC5), double(inputs.TC6), double(inputs.TC7), double(inputs.TC8)};
    for (size_t k = 0; k < kThermocouples; k++) {
        // the maker's 1 % of 1000 degrees
        CHECK(std::abs(read[k] - set[k]) <= 10);
    }
    CHECK(std::abs(double(diagnostics.Battery_Volts) - 12.5) < 0.1);
    CHECK(std::abs(double(diagnostics.E888_Int_Temp) - 45) <= 2);
    CHECK(double(diagnostics.Firmware_Version) >= 1.0 && double(diagnostics.Firmware_Version) < 10.0);
    CHECK_EQ(b.tc8.soc.can->bit_rate(), 1'000'000u);
    CHECK_EQ(b.tc8.m().reset_count(), 1u);
}

TEST(an_open_input_reads_as_the_maker_says) {
    const std::vector<uint8_t> image = image_or_skip();
    if (image.empty()) {
        return;
    }
    Bench b(image);
    b.tc8.inputs->open[0] = true;
    b.run(1.0);
    const auto frames = b.by_id();
    CHECK(frames.contains(0x0F0));
    for (const CanFrame& f : frames.at(0x0F0)) {
        if (f.data[0] >> 5 == 0 && &f == &frames.at(0x0F0).back()) {
            CHECK(word(f, 4) / 4.0 >= 1050 && word(f, 4) / 4.0 <= 1250);
        }
    }
}

TEST(the_makers_programming_messages_and_a_power_cycle) {
    const std::vector<uint8_t> image = image_or_skip();
    if (image.empty()) {
        return;
    }
    Bench b(image);
    b.tc8.inputs->celsius.fill(300);
    b.run(0.5);
    b.program(4, 1, 0x345);  // degrees, 20 Hz
    CHECK(b.tc8.soc.flash->sectors_erased() >= 1);
    const std::vector<uint8_t> after(b.tc8.flash().begin(), b.tc8.flash().end());
    CHECK(after != image);
    // and what is known of the firmware goes on being about the same one
    CHECK_EQ(hcs12::firmware_hash(code_of(b.tc8)), hcs12::firmware_hash(std::span(image).last(0x4000)));

    Bench again(after);
    again.tc8.inputs->celsius.fill(300);
    again.run(2.0);
    const auto frames = again.by_id();
    CHECK_EQ(frames.size(), 3u);
    for (const uint32_t id : {0x345u, 0x346u, 0x347u}) {
        CHECK(frames.contains(id));
    }
    if (frames.contains(0x345)) {
        const auto& temperatures = frames.at(0x345);
        CHECK(temperatures.size() >= 35 && temperatures.size() <= 45);
        for (size_t channel = 0; channel < 4; channel++) {
            CHECK(std::abs(word(temperatures.back(), 2 * channel) / 10.0 - 300) <= 10);
        }
    }
}

TEST(millivolts_and_a_slow_rate) {
    const std::vector<uint8_t> image = image_or_skip();
    if (image.empty()) {
        return;
    }
    Bench b(image);
    b.run(0.5);
    b.program(5, 4, 0x100);  // 1 Hz
    Bench again(std::vector<uint8_t>(b.tc8.flash().begin(), b.tc8.flash().end()));
    again.tc8.inputs->celsius[4] = 700;
    again.run(5.0);
    const auto frames = again.by_id();
    CHECK(frames.contains(0x101));
    if (frames.contains(0x101)) {
        CHECK(frames.at(0x101).size() >= 4 && frames.at(0x101).size() <= 6);
        // (within 1.5 %: what is sent has the unit's own calibration of each channel in it, the pin's voltage has not)
        const double millivolts = 1000 * again.tc8.inputs->pin_volts(4);
        CHECK(std::abs(word(frames.at(0x101).back(), 0) - millivolts) <= 0.015 * millivolts);
    }
}

TEST(other_messages_change_nothing) {
    const std::vector<uint8_t> image = image_or_skip();
    if (image.empty()) {
        return;
    }
    Bench b(image);
    b.run(0.3);
    b.send(0x008, {0x03, 'C', 'A', 'N', 'I', 'D', 0x01, 0x23});  // the last without the first two
    b.send(0x008, {});
    b.send(0x7FF, {1, 2, 3});
    b.run(0.5);
    CHECK_EQ(b.tc8.soc.flash->sectors_erased(), 0u);
    CHECK(std::ranges::equal(b.tc8.flash(), image));
    CHECK_EQ(b.tc8.m().reset_count(), 1u);
}

TEST(every_engine_sends_the_same_frames) {
    const std::vector<uint8_t> image = image_or_skip();
    if (image.empty()) {
        return;
    }
    std::vector<std::pair<uint64_t, CanFrame>> expected;
    uint64_t cycles = 0;
    for (const hcs12::CpuEngine engine : {hcs12::CpuEngine::Interpreter, hcs12::CpuEngine::Block, hcs12::CpuEngine::Jit}) {
        Bench b(image, engine);
        b.tc8.inputs->celsius[3] = 640;
        b.run(0.3);
        b.program(4, 0, 0x222);
        b.run(0.3);
        if (engine == hcs12::CpuEngine::Interpreter) {
            expected = b.world.got;
            cycles = b.tc8.m().cpu.cycles;
            CHECK(expected.size() > 100);
            continue;
        }
        CHECK_EQ(b.tc8.m().cpu.cycles, cycles);
        CHECK_EQ(b.world.got.size(), expected.size());
        for (size_t k = 0; k < std::min(expected.size(), b.world.got.size()); k++) {
            if (b.world.got[k].first != expected[k].first || b.world.got[k].second.id != expected[k].second.id ||
                b.world.got[k].second.data != expected[k].second.data) {
                CHECK_EQ(k, expected.size());  // the first frame that differs
                break;
            }
        }
    }
}
