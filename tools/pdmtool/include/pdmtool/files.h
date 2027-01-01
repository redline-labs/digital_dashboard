// The files pdmtool reads and writes: a .pdm file, or the image made from one with what is stored behind it.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pdm_config/model.h"

namespace pdmtool {

std::vector<uint8_t> read_bytes(const std::filesystem::path& path);
std::string read_text(const std::filesystem::path& path);
// Replaces a file only once the new contents are complete. Throws if it cannot.
void write_bytes(const std::filesystem::path& path, std::span<const uint8_t> bytes);
void write_text(const std::filesystem::path& path, std::string_view text);

// What goes into a unit.
struct Loaded {
    std::vector<uint8_t> data;                // the image, and the stored configuration behind it
    size_t image_bytes = 0;                   // of that
    std::optional<pdm_config::PdmType> type;  // nothing for an image that does not say which model it is for
    std::string summary;                      // one line for a person
    // Things that compile, as PDM Manager would, and cannot do what was meant. Worth refusing.
    std::vector<std::string> problems;
    bool complete = true;  // false: the .pdm file did not fit behind the image, so it cannot be pulled back out
};

// Compiles a .pdm file, or takes an image as it is (told apart by what is in them). An image's model comes from the
// configuration stored behind it, or from the manifest.json of the backup it is in: the image itself is the same for
// every model.
Loaded load_configuration(const std::filesystem::path& path);

std::optional<pdm_config::PdmType> parse_type(std::string_view name);

}  // namespace pdmtool
