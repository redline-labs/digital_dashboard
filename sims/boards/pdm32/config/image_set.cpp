#include "pdm32/config/image_set.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <stdexcept>

#include "common/files.h"
#include "pdm32/config/current_cal.h"
#include "pdm_config/compiler.h"
#include "pdm_config/layout.h"
#include "pdm_config/pdm_file.h"
#include "pdm_config/stored_config.h"

namespace sim::pdm32::config {

namespace layout = pdm_config::layout;

namespace {

void only_these(const nlohmann::json& j, const std::string& what, std::initializer_list<std::string_view> keys) {
    for (const auto& [key, value] : j.items()) {
        if (std::ranges::find(keys, std::string_view(key)) == keys.end()) {
            throw std::runtime_error(what + ": unknown \"" + key + "\"");
        }
    }
}

std::filesystem::path existing_file(const nlohmann::json& j, const std::string& what, const std::string& base_dir) {
    std::filesystem::path path = j.get<std::string>();
    if (path.is_relative()) {
        path = std::filesystem::path(base_dir) / path;
    }
    if (!std::filesystem::is_regular_file(path)) {
        throw std::runtime_error(what + ": cannot open " + path.string());
    }
    return path;
}

// What PDM Manager would have put in the unit for a .pdm file: the image, and the file itself behind it.
std::vector<uint8_t> programmed(const pdm_config::Configuration& configuration) {
    const pdm_config::Compiled compiled = pdm_config::compile(configuration);
    const pdm_config::Stored stored = pdm_config::store(compiled, pdm_config::write_pdm(configuration),
                                                        layout::kConfigLimit - compiled.image.size());
    std::vector<uint8_t> out = compiled.image;
    out.insert(out.end(), stored.block.begin(), stored.block.end());
    return out;
}

}  // namespace

const FlashBlock* ImageSet::find(const std::string& name) const {
    for (const FlashBlock& b : blocks) {
        if (b.name == name) {
            return &b;
        }
    }
    return nullptr;
}

std::vector<uint8_t> build_factory(uint16_t serial) {
    std::vector<uint8_t> block(layout::kFactoryEnd - layout::kFactory, 0xFF);
    const auto put = [&](uint16_t addr, uint8_t v) { block[addr - layout::kFactory] = v; };
    // the legacy serial: the firmware takes (the first 32-bit word - 0x800) >> 1
    const uint32_t word = 2 * uint32_t(serial) + 0x800;
    put(0x0462, uint8_t(word >> 24));
    put(0x0463, uint8_t(word >> 16));
    put(layout::kFactorySerial, uint8_t(word >> 8));
    put(layout::kFactorySerial + 1, uint8_t(word));
    put(layout::kFactoryModel, 0);  // PDM32
    put(0x0469, 0);                 // sub-type
    put(0x046A, 0);                 // hardware-revision gate: 0, so revision 0 (1 Mbit/s)
    put(0x046B, 0);
    // The password record of a unit without one. Erased, it reads as locked.
    constexpr std::array<uint8_t, 11> kNoPassword{0, 0, 0, 0, 0, 0, 0, 0, 0x01, 0xAA, 0xAA};
    std::ranges::copy(kNoPassword, block.begin() + (layout::kUnlockA - layout::kFactory));
    return block;
}

pdm_config::Configuration configuration_from_rules(const nlohmann::json& rules) {
    pdm_config::Configuration c;
    std::array<double, layout::kInputs + 1> thresholds{};
    for (const auto& r : rules) {
        only_these(r, "config.rules", {"output", "input", "threshold_v", "max_current_a", "retries", "retry_delay_s"});
        // Read signed, so a negative number is refused below rather than wrapping into range.
        const int64_t output = r.value("output", int64_t{1});
        const int64_t input = r.value("input", int64_t{1});
        if (output < 1 || output > int64_t{layout::kOutputs} || input < 1 || input > int64_t{layout::kInputs}) {
            throw std::runtime_error("config.rules: output must be 1..32 and input 1..23");
        }
        const double threshold = r.value("threshold_v", 6.0);
        const std::string input_name = "Input " + std::to_string(input);
        double& seen = thresholds[static_cast<size_t>(input)];
        if (seen != 0 && seen != threshold) {
            throw std::runtime_error("config.rules: two thresholds for " + input_name);
        }
        if (seen == 0) {
            seen = threshold;
            pdm_config::InputPin pin{.pin = static_cast<size_t>(input - 1), .output = input_name};
            pin.operation.op = pdm_config::Operator::Greater;
            const double step = pin.operation.constant.step;
            pin.operation.constant.raw = static_cast<uint32_t>(std::clamp(std::lround(threshold / step), 0L, 254L));
            pin.operation.time_on.raw = 0;
            pin.operation.time_off.raw = 0;
            c.inputs.push_back(pin);
        }

        pdm_config::OutputPin pin{.pin = static_cast<size_t>(output - 1), .input = input_name};
        pin.condition.output = "Output " + std::to_string(output);
        const double most = pin.pin < layout::kHighCurrentOutputs ? 20 : 8;
        pin.max_current.raw = static_cast<uint32_t>(std::clamp(std::lround(r.value("max_current_a", most)), 1L, 25L));
        const int retries = r.value("retries", 0);
        pin.always_retry = retries < 0;
        pin.retries.raw = static_cast<uint32_t>(std::clamp(retries, 0, 254));
        pin.retry_delay.raw =
            static_cast<uint32_t>(std::clamp(std::lround(r.value("retry_delay_s", 1.0) / 0.02), 5L, 65535L));
        c.outputs.pins.push_back(pin);
    }
    return c;
}

ImageSet images_from_json(const nlohmann::json& given, const std::string& base_dir) {
    const nlohmann::json j = given.is_null() ? nlohmann::json::object() : given;
    only_these(j, "config", {"rules", "pdm", "current_cal", "files"});
    if (j.contains("rules") && j.contains("pdm")) {
        throw std::runtime_error("config: rules or pdm, not both");
    }
    ImageSet set;
    if (j.contains("pdm")) {
        const auto bytes = common::read_file(existing_file(j.at("pdm"), "config.pdm", base_dir));
        set.blocks.push_back(
            {"config", layout::kConfig, programmed(pdm_config::parse_pdm(std::string(bytes.begin(), bytes.end())))});
    } else {
        // Only the image: nobody pulls a file out of a few rules, and compressing it takes longer than all the rest.
        const auto rules = j.value("rules", nlohmann::json::array());
        set.blocks.push_back(
            {"config", layout::kConfig, pdm_config::compile(configuration_from_rules(rules)).image});
    }
    const auto cal = pdm_config::encode_current_cal(builtin_current_cal(j.value("current_cal", kDefaultCurrentCal)));
    set.blocks.push_back({"current_cal", layout::kCurrentCal, {cal.begin(), cal.end()}});
    set.blocks.push_back({"factory", layout::kFactory, build_factory()});

    const nlohmann::json files = j.value("files", nlohmann::json::object());
    only_these(files, "config.files", {"config", "current_cal", "factory"});
    for (FlashBlock& block : set.blocks) {
        if (files.contains(block.name)) {
            block.bytes = common::read_file(existing_file(files.at(block.name), "config.files." + block.name, base_dir));
        }
    }
    return set;
}

}  // namespace sim::pdm32::config
