#include "blackbox_flash_dump/dump.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <fstream>

namespace blackbox_flash_dump {

FlashImage read_flash(Loader& loader, const std::function<void(const Region&)>& progress) {
    FlashImage image;
    for (const Region& region : kFlash) {
        loader.read_range(region.base, region.size, image.emplace_back());
        if (progress) {
            progress(region);
        }
    }
    return image;
}

void prepare_directory(const std::filesystem::path& directory) {
    std::filesystem::create_directories(directory);
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const std::string name = entry.path().filename().string();
        if (name.starts_with("flash_") && name.ends_with(".bin")) {
            throw DumpError(directory.string() + " already holds a dump; choose another directory");
        }
    }
}

void write_file(const std::filesystem::path& path, std::span<const uint8_t> bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out) {
        throw DumpError("cannot write " + path.string());
    }
}

void write_flash(const std::filesystem::path& directory, const FlashImage& image) {
    for (size_t k = 0; k < kFlash.size(); k++) {
        write_file(directory / fmt::format("flash_{:06X}.bin", kFlash[k].base), image.at(k));
    }
}

void write_mismatch(const std::filesystem::path& directory, const FlashImage& first, const FlashImage& second) {
    for (size_t k = 0; k < kFlash.size(); k++) {
        write_file(directory / fmt::format("MISMATCH_pass1_{:06X}.bin", kFlash[k].base), first.at(k));
        write_file(directory / fmt::format("MISMATCH_pass2_{:06X}.bin", kFlash[k].base), second.at(k));
    }
}

std::vector<std::string> hex_dump(uint32_t address, std::span<const uint8_t> bytes) {
    std::vector<std::string> lines;
    for (size_t at = 0; at < bytes.size(); at += 16) {
        const auto row = bytes.subspan(at, std::min<size_t>(16, bytes.size() - at));
        std::string text;
        for (const uint8_t b : row) {
            text += b >= 0x20 && b < 0x7F ? static_cast<char>(b) : '.';
        }
        lines.push_back(fmt::format("{:06X}  {:47}  {}", address + at, hex(row), text));
    }
    return lines;
}

std::optional<uint16_t> filler(std::span<const uint8_t> bytes) {
    if (bytes.size() <= 2 || !std::ranges::equal(bytes.first(bytes.size() - 2), bytes.subspan(2))) {
        return std::nullopt;
    }
    return static_cast<uint16_t>(bytes[0] | bytes[1] << 8);
}

}  // namespace blackbox_flash_dump
