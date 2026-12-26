// A whole file, as bytes or as text. Both throw std::runtime_error naming the file: an image that could not be read
// must not become an empty one, which runs and does nothing.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace sim::common {

inline std::string read_text_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::error_code ignored;
    // a directory opens, and fails only at the first read
    if (!in || std::filesystem::is_directory(path, ignored)) {
        throw std::runtime_error("cannot read " + path.string());
    }
    std::string text;
    std::array<char, 65536> chunk;
    while (in.read(chunk.data(), std::streamsize(chunk.size())) || in.gcount() > 0) {
        text.append(chunk.data(), size_t(in.gcount()));
    }
    if (in.bad()) {
        throw std::runtime_error("cannot read " + path.string());
    }
    return text;
}

inline std::vector<uint8_t> read_file(const std::filesystem::path& path) {
    const std::string text = read_text_file(path);
    return {text.begin(), text.end()};
}

}  // namespace sim::common
