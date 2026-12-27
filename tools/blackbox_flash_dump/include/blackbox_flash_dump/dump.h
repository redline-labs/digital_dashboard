// A whole dump: the flash read twice and compared, and the files it becomes.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "blackbox_flash_dump/loader.h"

namespace blackbox_flash_dump {

struct Region {
    uint32_t base = 0;
    uint32_t size = 0;
};

// The XC2331D-20F's 160 KB. C0'F000 to C0'FFFF is the chip's own and reads as filler.
inline constexpr auto kFlash = std::to_array<Region>({
    {0xC0'0000, 0xF000},
    {0xC1'0000, 0x10000},
    {0xC2'0000, 0x1000},
    {0xC4'0000, 0x8000},
});

// One image per region, in kFlash's order. `progress` hears of each region that is done.
using FlashImage = std::vector<std::vector<uint8_t>>;
FlashImage read_flash(Loader& loader, const std::function<void(const Region&)>& progress = {});

// Makes the directory; throws if it holds a dump already. For before the unit is touched.
void prepare_directory(const std::filesystem::path& directory);

// flash_C00000.bin and so on, which is what `sim serve blackbox --dump` takes.
void write_flash(const std::filesystem::path& directory, const FlashImage& image);
// Two passes that differ, under names that nothing takes for a dump.
void write_mismatch(const std::filesystem::path& directory, const FlashImage& first, const FlashImage& second);

void write_file(const std::filesystem::path& path, std::span<const uint8_t> bytes);

// "C10010  41 42 00 ...  AB.", 16 bytes to a line.
std::vector<std::string> hex_dump(uint32_t address, std::span<const uint8_t> bytes);
// The word `bytes` is nothing but repetitions of, if so: filler rather than contents.
std::optional<uint16_t> filler(std::span<const uint8_t> bytes);

}  // namespace blackbox_flash_dump
