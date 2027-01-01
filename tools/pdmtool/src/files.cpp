#include "pdmtool/files.h"

#include <fstream>
#include <iterator>
#include <stdexcept>

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include "pdm_config/compiler.h"
#include "pdm_config/image.h"
#include "pdm_config/layout.h"
#include "pdm_config/pdm_file.h"
#include "pdm_config/stored_config.h"

namespace pdmtool {

namespace layout = pdm_config::layout;

std::string read_text(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    // A directory opens, and fails at the first read.
    if (!in || in.peek() == std::ifstream::traits_type::eof()) {
        throw std::runtime_error("cannot read " + path.string() + (in.eof() ? ": it is empty" : ""));
    }
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::vector<uint8_t> read_bytes(const std::filesystem::path& path) {
    const std::string text = read_text(path);
    return {text.begin(), text.end()};
}

void write_text(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.close();
        if (!out) {
            throw std::runtime_error("cannot write " + path.string());
        }
    }
    std::filesystem::rename(temporary, path);
}

void write_bytes(const std::filesystem::path& path, std::span<const uint8_t> bytes) {
    write_text(path, {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
}

std::optional<pdm_config::PdmType> parse_type(std::string_view name) {
    using pdm_config::PdmType;
    for (const PdmType type : {PdmType::Pdm15, PdmType::Pdm16, PdmType::Pdm30, PdmType::Pdm32}) {
        if (name == pdm_config::to_string(type)) {
            return type;
        }
    }
    return std::nullopt;
}

namespace {

Loaded compiled(const std::string& text) {
    const pdm_config::Configuration configuration = pdm_config::parse_pdm(text);
    const pdm_config::Compiled made = pdm_config::compile(configuration);
    const pdm_config::Stored stored =
        pdm_config::store(made, pdm_config::write_pdm(configuration), layout::kConfigLimit - made.image.size());
    Loaded out{.data = made.image,
               .image_bytes = made.image.size(),
               .type = made.type,
               .summary = {},
               .problems = made.problems,
               .complete = stored.complete};
    out.data.insert(out.data.end(), stored.block.begin(), stored.block.end());
    out.summary = fmt::format("{}, {} of {} operations, {} of {} bytes ({} stored configuration)",
                              pdm_config::to_string(made.type), made.operations, layout::kLogicChannels,
                              out.data.size(), layout::kConfigLimit, stored.block.size());
    return out;
}

// The model in the configuration stored behind an image, or in the backup the image is part of.
std::optional<pdm_config::PdmType> type_of_image(std::span<const uint8_t> stored, const std::filesystem::path& path) {
    if (!stored.empty()) {
        try {
            if (const std::string file = pdm_config::stored_pdm_file(stored); !file.empty()) {
                return pdm_config::parse_pdm(file).type;
            }
        } catch (const pdm_config::ConfigError&) {
            // Damaged, or of another kind: then it does not say.
        }
    }
    std::ifstream in(path.parent_path() / "manifest.json");
    const auto manifest = nlohmann::json::parse(in, nullptr, false);
    if (manifest.is_object() && manifest.contains("model") && manifest["model"].is_string()) {
        return parse_type(manifest["model"].get<std::string>());
    }
    return std::nullopt;
}

}  // namespace

Loaded load_configuration(const std::filesystem::path& path) {
    const std::string text = read_text(path);
    if (text.front() != '\0') {
        return compiled(text);
    }
    Loaded out;
    out.data.assign(text.begin(), text.end());
    const pdm_config::SplitImage split = pdm_config::split_image(out.data);
    out.image_bytes = split.image.size();
    // Only what belongs to it: a dump may go on behind.
    const size_t stored = pdm_config::stored_length(split.stored);
    out.data.resize(out.image_bytes + (stored <= split.stored.size() ? stored : 0));
    const std::span<const uint8_t> behind = std::span<const uint8_t>(out.data).subspan(out.image_bytes);
    out.type = type_of_image(behind, path);
    out.complete = !behind.empty();
    out.summary = fmt::format("an image of {} bytes, {} of them a stored configuration", out.data.size(), behind.size());
    return out;
}

}  // namespace pdmtool
