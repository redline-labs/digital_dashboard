// Flashing with everything around it, against the fake unit: what is on disk before the question, what a "no" leaves
// behind, and that the backup can be flashed back.
#include "fake_unit.h"
#include "mctest/test.h"
#include "pdm_config/stored_config.h"
#include "pdmtool/files.h"
#include "pdmtool/flash.h"
#include "run_tool.h"

using namespace pdmtool;
using pdm_protocol::fake::error_of;
using pdm_protocol::fake::Unit;
using pdmtool::test::Scratch;

namespace {

struct Bench {
    Unit unit;
    Scratch dir;
    FlashPlan plan{.configuration = load_configuration(PDM_EXAMPLE), .serial = std::nullopt, .backups = dir / "backups"};
    bool yes = true;
    size_t asked = 0;
    std::function<void()> when_asked;
    std::optional<std::filesystem::path> backup;
    std::vector<uint8_t> before = unit.copy(0x1E20, 0x8000);

    std::string flash() {
        return error_of([&] {
            backup = pdmtool::flash(
                unit, plan,
                [&](const std::string&) {
                    ++asked;
                    if (when_asked) {
                        when_asked();
                    }
                    return yes;
                },
                [](std::string_view) {});
        });
    }
    bool untouched() const {
        return unit.erases == 0 && unit.bytes_programmed == 0 && unit.reason == 0 && unit.copy(0x1E20, 0x8000) == before;
    }
    bool runs(const std::vector<uint8_t>& data) const {
        return unit.reason == 0 && unit.copy(0x1E20, 0x1E20 + data.size()) == data;
    }
};

}  // namespace

TEST(flash_backs_up_then_asks_then_programs) {
    Bench b;
    b.when_asked = [&] {
        CHECK(b.untouched());
        const auto units = std::filesystem::directory_iterator(b.dir / "backups/1717");
        const std::filesystem::path saved = units->path();
        for (const char* name : {"image.s19", "manifest.json", "config.bin", "current_cal.bin", "factory.bin"}) {
            mctest::check(std::filesystem::exists(saved / name), std::string("backed up: ") + name);
        }
    };
    CHECK_EQ(b.flash(), "");
    CHECK_EQ(b.asked, 1);
    CHECK(b.runs(b.plan.configuration.data));
    CHECK(b.backup.has_value());
}

TEST(flash_a_no_changes_nothing) {
    Bench b;
    b.yes = false;
    CHECK_EQ(b.flash(), "");
    CHECK(!b.backup);
    CHECK(b.untouched());
}

TEST(flash_a_backup_goes_back) {
    Bench b;
    CHECK_EQ(b.flash(), "");
    const std::filesystem::path first = b.backup.value();
    // That unit had nothing stored behind its image: the model comes from the manifest.
    b.plan.configuration = load_configuration(first / "config.bin");
    CHECK(b.plan.configuration.type == pdm_config::PdmType::Pdm32);
    CHECK_EQ(b.flash(), "");
    CHECK(b.unit.copy(0x1E20, 0x8000) == b.before);
}

TEST(flash_does_not_ask_about_a_unit_that_cannot_take_it) {
    Bench wrong_model;
    wrong_model.plan.configuration.type = pdm_config::PdmType::Pdm16;
    CHECK(wrong_model.flash().contains("is for a PDM16"));
    Bench unsaid;
    unsaid.plan.configuration.type.reset();
    CHECK(unsaid.flash().contains("--type"));
    Bench no_disk;
    write_text(no_disk.dir / "backups", "a file where the directory should go");
    CHECK(no_disk.flash() != "");
    Bench locked;
    locked.unit.unlock_flags = 0;
    CHECK(locked.flash().contains("password"));
    Bench absent;
    absent.plan.serial = 42;
    CHECK(absent.flash() != "");
    for (const Bench* b : {&wrong_model, &unsaid, &no_disk, &locked, &absent}) {
        CHECK_EQ(b->asked, 0);
        CHECK(b->untouched());
    }
}

TEST(flash_says_what_a_failure_means) {
    Bench b;
    b.unit.programmed = [&](uint16_t address) {
        if (address == 0x1E80) {
            b.unit.memory[address] = 0xFF;  // a cell that does not take it
        }
    };
    const std::string error = b.flash();
    CHECK(error.contains("outputs may be off"));
    CHECK(error.contains((b.dir / "backups/1717").string()));
    b.unit.programmed = {};
    CHECK_EQ(b.flash(), "");
    CHECK(b.runs(b.plan.configuration.data));
}

TEST(flash_not_over_a_network) {
    CHECK(may_flash_over("pcan:0") && may_flash_over("socketcan:can0") && may_flash_over("motec:0"));
    CHECK(!may_flash_over("zenoh:vehicle/can0") && !may_flash_over("zenoh:"));
}
