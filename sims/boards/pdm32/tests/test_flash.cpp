// libs/pdm_protocol against the firmware itself: a simulated PDM32 on a CAN bus, scanned, read, backed up and
// programmed, and then running what was programmed. Nothing here is a model of the protocol -- the unit's end of it is
// MoTeC's code. Skips without the image.
#include "firmware_path.h"
#include "mctest/test.h"
#include "pdm32/config/image_set.h"
#include "pdm32/top/instance.h"
#include "pdm32/top/probe.h"
#include "pdm_config/compiler.h"
#include "pdm_config/image.h"
#include "pdm_config/pdm_file.h"
#include "pdm_config/stored_config.h"
#include "pdm_protocol/programmer.h"
#include "sim_link.h"

using namespace sim;
using namespace sim::pdm32;
using namespace pdm_protocol;
using namespace std::chrono_literals;
using nlohmann::json;
using test::SimLink;
namespace layout = pdm_config::layout;

namespace {

struct Bench {
    explicit Bench(config::ImageSet images) {
        InstanceConfig cfg;
        cfg.firmware_path = test::firmware_hex();
        cfg.images = std::move(images);
        unit = std::make_unique<Instance>(cfg);
        unit->run_until_seconds(0.3);
        link = std::make_unique<SimLink>(*unit);
    }
    explicit Bench(const json& config) : Bench(config::images_from_json(config, "")) {}
    std::vector<uint8_t> flash(size_t from, size_t to) {
        const auto& bytes = unit->m().mem.bytes;
        return {bytes.begin() + static_cast<std::ptrdiff_t>(from), bytes.begin() + static_cast<std::ptrdiff_t>(to)};
    }
    bool output_on(size_t output) {
        // The switch's own input, not what the firmware says of it: that it stops updating when it is halted.
        std::string error;
        return read_name(*unit, "out[" + std::to_string(output) + "].pin", error) == 1.0;
    }
    std::unique_ptr<Instance> unit;
    std::unique_ptr<SimLink> link;
};

// Input 1 to output 1, as the unit has it at first, and input 2 to output 5, as it gets programmed.
const json kBefore{{"rules", {{{"input", 1}, {"output", 1}}}}};
const json kAfter{{{"input", 2}, {"output", 5}}};

struct Programmed {
    pdm_config::Configuration configuration = config::configuration_from_rules(kAfter);
    std::string file = pdm_config::write_pdm(configuration);
    std::vector<uint8_t> data;
    Programmed() {
        const auto compiled = pdm_config::compile(configuration);
        data = compiled.image;
        const auto stored = pdm_config::store(compiled, file, layout::kConfigLimit - data.size());
        data.insert(data.end(), stored.block.begin(), stored.block.end());
    }
};

bool no_firmware() {
    if (test::firmware_hex().empty()) {
        mctest::skip("no firmware image");
        return true;
    }
    return false;
}

std::string error_of(const std::function<void()>& call) {
    try {
        call();
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

}  // namespace

TEST(flash_the_unit_is_found_and_read) {
    if (no_firmware()) {
        return;
    }
    Bench b(kBefore);
    const auto found = discover(*b.link, 1500ms);
    CHECK_EQ(found.size(), 1);
    CHECK_EQ(found.at(0).serial, 1);
    ReadSession session(*b.link);
    session.connect(1, found.at(0).nodes);
    const UnitInfo info = session.info();
    CHECK(info.type == pdm_config::PdmType::Pdm32);
    CHECK(info.firmware.starts_with("PDM V1.91U"));
    CHECK_EQ(session.halt_reason(), "");
    CHECK(!session.is_locked());
    CHECK(session.read_config() == config::images_from_json(kBefore, "").find("config")->bytes);
    CHECK(session.read_memory(0x8000, 0x1234) == b.flash(0x8000, 0x9234));
    for (const size_t length : {size_t{1}, size_t{2}, size_t{3}, size_t{8}, size_t{64}, size_t{65}}) {
        CHECK(session.read(wire::Region::Config, 1, length) == b.flash(0x1E21, 0x1E21 + length));
    }
    CHECK_EQ(session.retries(), 0);

    // Let go, it is back on its idle nodes soon.
    session.disconnect();
    b.link->pass(2500ms);
    CHECK(discover(*b.link, 1500ms, 1).at(0).nodes == wire::kIdleNodes);
    CHECK_EQ(b.unit->m().reset_count(), 1);
}

TEST(flash_a_silent_unit_is_found) {
    if (no_firmware()) {
        return;
    }
    // CAN transmission switched off by the configuration: no stream and no beacon, until asked.
    pdm_config::Configuration quiet;
    quiet.can_outputs.always_transmit = false;
    quiet.can_outputs.input = "PDM.Constants.False";
    config::ImageSet images = config::images_from_json(json::object(), "");
    images.blocks[0].bytes = pdm_config::compile(quiet).image;
    Bench b(std::move(images));
    const auto sent = [&] { return b.unit->board.soc.mscan->frames_sent(); };
    b.link->pass(500ms);
    const auto before = sent();
    b.link->pass(2s);
    CHECK_EQ(sent(), before);
    CHECK_EQ(discover(*b.link, 1200ms).size(), 1);
}

TEST(flash_programs_the_unit_and_it_runs_that) {
    if (no_firmware()) {
        return;
    }
    Bench b(kBefore);
    for (const char* input : {"in[1].v", "in[2].v"}) {
        CHECK_EQ(set_name(*b.unit, input, 12.0, false), "");
    }
    b.link->pass(500ms);
    CHECK(b.output_on(1) && !b.output_on(5));

    const Programmed next;
    const auto factory = b.flash(0x0462, 0x0500);
    const auto rest = b.flash(0x7A80, 0x8000);
    ReadSession session(*b.link);
    session.connect(1);
    const Backup backup = Backup::read(session);
    CHECK(b.output_on(1));  // looking changes nothing
    bool off_while_erasing = false;
    Programmer(session).program(pdm_config::PdmType::Pdm32, next.data, backup, [&](std::string_view step) {
        off_while_erasing |= step == "Erasing" && !b.output_on(1);
    });
    CHECK(off_while_erasing);

    CHECK(b.flash(0x1E20, 0x1E20 + next.data.size()) == next.data);
    CHECK(std::ranges::all_of(b.flash(0x1E20 + next.data.size(), 0x7A80), [](uint8_t v) { return v == 0xFF; }));
    CHECK(b.flash(0x0462, 0x0500) == factory);
    CHECK(b.flash(0x7A80, 0x8000) == rest);
    const auto stored = session.read_config();
    CHECK_EQ(pdm_config::stored_pdm_file(pdm_config::split_image(stored).stored), next.file);
    b.link->pass(500ms);
    CHECK(!b.output_on(1) && b.output_on(5));

    // And the backup puts it back as it was.
    Image image = backup.image();
    std::vector<uint8_t> old;
    for (uint32_t a = 0x1E20; a < 0x7A80; ++a) {
        old.push_back(image.at(a));
    }
    old.resize(pdm_config::image_length(old));
    Programmer(session).program(pdm_config::PdmType::Pdm32, old, backup);
    b.link->pass(500ms);
    CHECK(b.output_on(1) && !b.output_on(5));
}

TEST(flash_survives_lost_frames) {
    if (no_firmware()) {
        return;
    }
    // One lost frame per run, spread over a whole programming: the real flow control, buffers and timeouts.
    const Programmed next;
    size_t total = 0;
    for (size_t k = 0; k <= 12; ++k) {
        Bench b(kBefore);
        ReadSession session(*b.link, 300ms);
        session.connect(1);
        const Backup backup = Backup::read(session);
        const size_t before = b.link->frames;
        b.link->lose = k == 0 ? 0 : before + total * k / 13;
        const std::string error = error_of([&] { Programmer(session).program(pdm_config::PdmType::Pdm32, next.data, backup); });
        total = k == 0 ? b.link->frames - before : total;
        mctest::check(error.empty() && b.flash(0x1E20, 0x1E20 + next.data.size()) == next.data,
                      "frame " + std::to_string(b.link->lose - before) + " lost: " + error);
    }
}

TEST(flash_an_interrupted_unit_takes_it_again) {
    if (no_firmware()) {
        return;
    }
    const Programmed next;
    Bench b(kBefore);
    {
        ReadSession session(*b.link, 300ms);
        session.connect(1);
        const Backup backup = Backup::read(session);
        struct CableOff {};
        try {
            Programmer(session).program(pdm_config::PdmType::Pdm32, next.data, backup, [&](std::string_view step) {
                if (step.starts_with("Writing")) {
                    throw CableOff{};
                }
            });
        } catch (const CableOff&) {
        }
    }
    // Power off and on with nothing in the flash: an error the unit reports, and it still talks.
    b.unit->power_on();
    b.link->pass(1s);
    ReadSession session(*b.link);
    session.connect(1, discover(*b.link, 1500ms, 1).at(0).nodes);
    CHECK(!session.halt_reason().empty());
    Programmer(session).program(pdm_config::PdmType::Pdm32, next.data, Backup::read(session));
    CHECK_EQ(session.halt_reason(), "");
}

TEST(flash_a_locked_unit_is_left_alone) {
    if (no_firmware()) {
        return;
    }
    config::ImageSet images = config::images_from_json(kBefore, "");
    for (config::FlashBlock& block : images.blocks) {
        if (block.name == "factory") {
            std::fill(block.bytes.begin() + (layout::kUnlockA - layout::kFactory), block.bytes.end(), uint8_t{0xFF});
        }
    }
    Bench b(std::move(images));
    ReadSession session(*b.link);
    session.connect(1);
    CHECK(session.is_locked());
    CHECK(error_of([&] { (void)check_unit(session, pdm_config::PdmType::Pdm32, Programmed().data); }).contains("password"));
}
