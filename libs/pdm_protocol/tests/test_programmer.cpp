// Programming a unit: what has to be in the flash afterwards and what must not have been touched, on a good bus, on
// one that loses any single frame, and with units that must be left alone.
#include "fake_unit.h"
#include "mctest/test.h"
#include "pdm_protocol/programmer.h"

using namespace pdm_protocol;
using namespace std::chrono_literals;
using fake::error_of;
using fake::Unit;
using pdm_config::PdmType;

namespace
{

// A configuration that is not the unit's, and something stored behind it. The
// length is one where the last write is a single byte.
std::vector<uint8_t> new_data()
{
    pdm_config::Configuration c;
    c.conditions.push_back({ .output = "A",
        .groups = { { .operations = { { .left = "PDM.Temperature", .op = pdm_config::Operator::Greater, .constant = { .raw = 90 } } } } } });
    std::vector<uint8_t> data = pdm_config::compile(c).image;
    while (data.size() % 128 != 1 || data.size() < 2000)
    {
        data.push_back(static_cast<uint8_t>(data.size()));
    }
    return data;
}

struct Bench
{
    Unit unit;
    ReadSession session { unit, 100ms };
    std::vector<uint8_t> data = new_data();
    std::vector<uint8_t> below = unit.copy(0, 0x1E20);
    std::vector<uint8_t> above = unit.copy(0x7A80, 0x10000);

    Bench() { session.connect(1717); }

    std::string program(PdmType type = PdmType::Pdm32)
    {
        return error_of([&] {
            const Backup backup = Backup::read(session);
            Programmer(session).program(type, data, backup);
        });
    }
    bool holds_the_data() const
    {
        return std::ranges::equal(unit.copy(0x1E20, 0x1E20 + data.size()), data)
               && std::ranges::all_of(unit.copy(0x1E20 + data.size(), 0x7A80), [](uint8_t b) { return b == 0xFF; });
    }
    bool rest_is_untouched() const
    {
        // RAM aside: the fake keeps its control words there.
        const auto flash = unit.copy(0x0462, 0x0500);
        return std::ranges::equal(flash, std::span(below).subspan(0x0462, flash.size()))
               && unit.copy(0x7A80, 0x10000) == above;
    }
    bool is_untouched() const { return unit.erases == 0 && unit.bytes_programmed == 0 && unit.reason == 0; }
};

} // namespace

TEST(programmer_replaces_the_configuration)
{
    Bench b;
    std::vector<std::string> steps;
    const Backup backup = Backup::read(b.session);
    Programmer(b.session).program(PdmType::Pdm32, b.data, backup, [&](std::string_view s) { steps.emplace_back(s); });
    CHECK(b.holds_the_data());
    CHECK(b.rest_is_untouched());
    CHECK_EQ(b.unit.reason, 0);
    CHECK_EQ(b.unit.erases, 1);
    CHECK_EQ(b.unit.bytes_programmed, b.data.size());
    CHECK_EQ(steps.size(), 5);
    CHECK_EQ(b.session.read_config().size(), pdm_config::split_image(b.data).image.size());
}

TEST(programmer_erases_nothing_but_the_configuration)
{
    Bench b;
    CHECK_EQ(b.program(), "");
    CHECK_EQ(b.unit.erased_from, 0x1E20);
    CHECK_EQ(b.unit.erased_to, 0x7A80); // the password record, then the calibration
    size_t erases = 0;
    for (const auto& f : b.unit.heard)
    {
        erases += !f.isExtended && (f.id & 15) == 10 ? 1 : 0;
    }
    CHECK_EQ(erases, 1);
}

TEST(programmer_backs_up_what_cannot_be_made_again)
{
    Bench b;
    const Backup backup = Backup::read(b.session);
    CHECK_EQ(backup.unit().serial, 1717);
    for (const auto& [from, to] : { std::pair { 0x0462, 0x0500 }, std::pair { 0x1E20, 0x8000 } })
    {
        for (int a = from; a < to; ++a)
        {
            if (backup.image().at(static_cast<uint32_t>(a)) != b.unit.memory[static_cast<size_t>(a)])
            {
                mctest::check(false, "the backup at " + std::to_string(a));
                return;
            }
        }
    }
    // A backup of one unit is none of another.
    Bench other;
    other.unit.serial = 42;
    other.unit.nodes = wire::kIdleNodes;
    other.session.connect(42);
    CHECK_EQ(error_of([&] { Programmer(other.session).program(PdmType::Pdm32, other.data, backup); }), "the backup is of another PDM");
    CHECK(other.is_untouched());
}

TEST(programmer_leaves_units_alone_that_cannot_take_it)
{
    const auto refuses = [](std::string_view why, const std::function<void(Bench&)>& change, PdmType type = PdmType::Pdm32) {
        Bench b;
        change(b);
        const std::string error = b.program(type);
        mctest::check(error.contains(why), "refused because \"" + std::string(why) + "\", said \"" + error + "\"");
        mctest::check(b.is_untouched(), "untouched: " + std::string(why));
    };
    refuses("is for a PDM16, but this is a PDM32", [](Bench&) { }, PdmType::Pdm16);
    refuses("a model we do not know", [](Bench& b) { b.unit.memory[0x0463] = 7; });
    refuses("firmware 1.9x, but the PDM runs \"PDM V1.80\"", [](Bench& b) { b.unit.put(0xF000 + 13, std::string_view("PDM V1.80")); b.unit.memory[0xF000 + 22] = 0; });
    refuses("password", [](Bench& b) { b.unit.unlock_flags = 0; });
    refuses("damaged", [](Bench& b) { b.data[100] ^= 1; });
    refuses("too large", [](Bench& b) { b.data.resize(0x5C61); });
    refuses("too old to link", [](Bench& b) {
        pdm_config::Configuration c;
        c.outputs.pins.push_back({ .pin = 8, .input = "PDM.Constants.True", .condition = { .output = "X" }, .linked_output = { .raw = 9 } });
        b.data = pdm_config::compile(c).image;
        b.unit.memory[0x0465] = 2;
    });
}

TEST(programmer_survives_any_lost_frame)
{
    // How many frames a programming is, then one run for each of them lost. The
    // backup is read before, on a good bus.
    const auto run = [](size_t lose, size_t& frames) {
        Bench b;
        const Backup backup = Backup::read(b.session);
        frames = 0;
        const auto bus = [&](helpers::CanFrame&) { return frames++ != lose; };
        b.unit.to_unit = bus;
        b.unit.from_unit = bus;
        const std::string error = error_of([&] { Programmer(b.session).program(PdmType::Pdm32, b.data, backup); });
        return error == "" && b.holds_the_data() && b.rest_is_untouched() && b.unit.reason == 0;
    };
    size_t frames = 0;
    CHECK(run(~size_t { 0 }, frames));
    // All of the programming, but only some of the long read at the end.
    const size_t total = frames;
    CHECK(total > 1000);
    for (size_t lose = 0; lose < total; lose += lose < 1400 ? 1 : 97)
    {
        size_t ignored = 0;
        mctest::check(run(lose, ignored), "with frame " + std::to_string(lose) + " lost");
    }
}

TEST(programmer_notices_a_cell_that_does_not_take_it)
{
    Bench b;
    b.unit.programmed = [&](uint16_t address) {
        if (address == 0x1F00)
        {
            b.unit.memory[address] ^= 0x10;
        }
    };
    CHECK(b.program().contains("did not store the data at 128 correctly"));
    CHECK(b.rest_is_untouched());
    CHECK_EQ(b.unit.reason, 1); // halted
    // Trying again, with the trouble gone, is all it takes.
    b.unit.programmed = {};
    CHECK_EQ(b.program(), "");
    CHECK(b.holds_the_data());
}

TEST(programmer_recovers_an_interrupted_unit)
{
    Bench b;
    const Backup backup = Backup::read(b.session);
    size_t writes = 0;
    b.unit.to_unit = [&](helpers::CanFrame& f) {
        writes += (f.id & 15) == 13 ? 1 : 0;
        return writes < 6; // the cable comes off
    };
    CHECK(!error_of([&] { Programmer(b.session).program(PdmType::Pdm32, b.data, backup); }).empty());
    CHECK(!b.holds_the_data());
    b.unit.to_unit = {};
    ReadSession again(b.unit, 100ms);
    again.connect(1717);
    CHECK_EQ(again.halt_reason(), "halted by a computer");
    Programmer(again).program(PdmType::Pdm32, b.data, Backup::read(again));
    CHECK(b.holds_the_data());
    CHECK(b.rest_is_untouched());
}

TEST(programmer_reports_a_unit_that_does_not_start)
{
    Bench b;
    const Backup backup = Backup::read(b.session);
    bool restarted = false;
    b.unit.from_unit = [&](helpers::CanFrame&) {
        restarted |= b.unit.nodes == wire::kIdleNodes;
        b.unit.reason = restarted ? 6 : b.unit.reason;
        return true;
    };
    b.unit.beacons = false;
    CHECK_EQ(error_of([&] { Programmer(b.session).program(PdmType::Pdm32, b.data, backup); }), "the PDM did not start: not calibrated");
}

TEST(programmer_notices_a_lost_calibration)
{
    Bench b;
    b.unit.programmed = [&](uint16_t) { b.unit.memory[0x7B10] = 0; };
    CHECK(b.program().contains("calibration or password record changed"));
}
