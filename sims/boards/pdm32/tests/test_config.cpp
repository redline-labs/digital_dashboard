// The flash images a simulated unit starts with: the configuration from rules and from a file, the calibration and the
// sense hardware it stands for, the factory block.
#include <unistd.h>

#include <filesystem>
#include <fstream>

#include "mctest/test.h"
#include "pdm32/config/current_cal.h"
#include "pdm32/config/current_cal_dumped.h"
#include "pdm32/config/image_set.h"
#include "pdm_config/compiler.h"
#include "pdm_config/image.h"
#include "pdm_config/pdm_file.h"
#include "pdm_config/stored_config.h"

using namespace sim::pdm32::config;
using nlohmann::json;
namespace layout = pdm_config::layout;

namespace {

bool refuses(const json& j) {
    try {
        (void)images_from_json(j, "");
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

}  // namespace

TEST(config_rules_are_compiled) {
    const ImageSet set = images_from_json(
        {{"rules", {{{"input", 2}, {"output", 9}, {"retries", -1}}, {{"input", 2}, {"output", 10}, {"max_current_a", 3}}}}}, "");
    const FlashBlock* config = set.find("config");
    CHECK(config != nullptr && config->address == 0x1E20);
    const auto split = pdm_config::split_image(config->bytes);
    CHECK(split.stored.empty());
    const auto at = [&](size_t address) { return split.image[address - layout::kConfig]; };
    CHECK_EQ(at(layout::kInputCount), 1);  // one input pin for both
    const size_t ninth = layout::kOutputConfig + 8 * layout::kOutputConfigBytes;
    CHECK_EQ(at(ninth + layout::kOutMask), 1);
    CHECK_EQ(at(ninth + layout::kOutRetries), 0xFF);
    CHECK_EQ(at(ninth + layout::kOutputConfigBytes + layout::kOutChannelLo), at(ninth + layout::kOutChannelLo));
    CHECK_EQ(at(layout::kStreamIdrs), 0x500 >> 3);
}

TEST(config_refuses_what_it_does_not_know) {
    CHECK(!refuses(json::object()));
    CHECK(refuses({{"builder", "input_to_output"}}));
    CHECK(refuses({{"rules", {{{"treshold_v", 3}}}}}));
    CHECK(refuses({{"rules", {{{"output", 33}}}}}));
    CHECK(refuses({{"rules", {{{"output", -1}}}}}));
    CHECK(refuses({{"rules", {{{"input", 24}}}}}));
    CHECK(refuses({{"rules", {{{"output", 1}}, {{"output", 1}}}}}));  // the compiler's refusal
    CHECK(refuses({{"rules", {{{"output", 1}}, {{"output", 2}, {"threshold_v", 3}}}}}));
    CHECK(refuses({{"rules", json::array()}, {"pdm", "x.pdm"}}));
    CHECK(refuses({{"pdm", "/nonexistent.pdm"}}));
    CHECK(refuses({{"files", {{"config", "/nonexistent.bin"}}}}));
    CHECK(refuses({{"files", {{"bootloader", "x"}}}}));
    CHECK(refuses({{"current_cal", "sn9999"}}));
}

TEST(config_from_a_file_has_the_file_stored_behind_it) {
    const auto path = std::filesystem::temp_directory_path() / (std::to_string(::getpid()) + "_pdm32.pdm");
    const pdm_config::Configuration c = configuration_from_rules({{{"input", 3}, {"output", 4}}});
    std::ofstream(path, std::ios::binary) << pdm_config::write_pdm(c);
    const ImageSet set = images_from_json({{"pdm", path.filename().string()}}, path.parent_path().string());
    std::filesystem::remove(path);
    const auto split = pdm_config::split_image(set.find("config")->bytes);
    CHECK(std::ranges::equal(split.image, pdm_config::compile(c).image));
    CHECK_EQ(pdm_config::stored_pdm_file(split.stored), pdm_config::write_pdm(c));
}

TEST(config_current_cal_default_is_the_dumped_unit) {
    // the compiled-in table re-encodes to the dumped block exactly: same length and the dump's CRC
    const auto cal = images_from_json(json::object(), "").find("current_cal")->bytes;
    CHECK_EQ(cal.size(), size_t(0x0486));
    CHECK_EQ((cal[cal.size() - 2] << 8) | cal.back(), kCurrentCalDumpedCrc);
    CHECK_EQ(kCurrentCalDumped.outputs[0].gain, 118);
    CHECK_EQ(kCurrentCalDumped.outputs[0].offset, 185);
    CHECK_EQ(kCurrentCalDumped.outputs[3].offset, -74);
}

TEST(config_current_cal_sense_inverse) {
    // the raw count the sense hardware must produce calibrates back to the wanted count (to within the cal's steps),
    // except past full scale, where the ADC saturates at 255 (on some outputs from about 225 counts, as on the unit)
    for (const OutputCurrentCal& o : kCurrentCalDumped.outputs) {
        const std::array<uint8_t, 256> raw = raw_for_count(o);
        for (size_t c = 0; c < 256; c++) {
            const size_t got = o.apply(raw[c]);
            CHECK(raw[c] == 255 ? got <= c : (got >= c && got <= c + 2));
        }
    }
    for (size_t c = 0; c < 256; c++) {
        CHECK_EQ(raw_for_count(builtin_current_cal("unity").outputs[5])[c], c);
    }
}

TEST(config_factory_block_is_a_pdm32) {
    const std::vector<uint8_t> f = build_factory(1234);
    CHECK_EQ(f[layout::kFactoryModel - layout::kFactory], 0);
    // the firmware's legacy serial: (the first 32-bit word - 0x800) >> 1
    const uint32_t word = (uint32_t(f[0]) << 24) | (uint32_t(f[1]) << 16) | (uint32_t(f[2]) << 8) | f[3];
    CHECK_EQ((word - 0x800) >> 1, 1234u);
    CHECK_EQ(build_factory()[3], 0x02);  // the default, serial 1: 0x00000802
}
