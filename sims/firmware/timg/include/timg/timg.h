// Trimble's .timg firmware container (BD992 and its family), read for a simulator.
//
//   +0      the preamble: 276 bytes, big-endian, starting 0xFFFF592A (or 0xFFFFA295). Its own Adler-32 at +8 covers
//           +0x10 to its end; +0x24 is the file's length; +0x14/+0x16/+0x18 give the section table's stride, count
//           and offset. Each section entry: an id (+0), a version (+2, +3), a length (+8) and its Adler-32 (+0xC).
//   then    the sections, back to back, in table order:
//             id 0  region A: what the Zynq boots from -- a UG585 boot header, the FSBL, the boot monitor
//             id 2  region B: a 256-byte little-endian sub-header, then the application as one zlib stream
//
// The flash holds the file without its preamble, so region A's boot header is at flash offset 0. The sub-header
// gives the application's inflated and compressed sizes, each with an Adler-32, and its entry point.
//
// parse() checks every length against the file and every checksum, so a truncated or edited image is refused with
// the field that is wrong rather than booted halfway. inflate_app() is bounded by the sub-header's size: a stream
// that would inflate past it is refused, not followed.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sim::firmware::timg {

inline constexpr uint32_t kMagic = 0xFFFF592A, kMagicAlternate = 0xFFFFA295;
inline constexpr uint32_t kSubHeaderSize = 256;
inline constexpr uint16_t kRegionA = 0, kRegionB = 2;
inline constexpr uint32_t kMaxApp = 256u << 20;  // more than any image inflates to; a bound, not a format limit

enum class Error : uint8_t {
    None,
    Truncated,              // shorter than the preamble, or than a length inside it says
    BadMagic,
    BadPreambleLength,
    BadPreambleChecksum,
    BadTotalLength,         // +0x24 is not the file's length
    BadSectionTable,        // stride, count or offset outside the preamble
    SectionOutsideFile,
    BadSectionChecksum,
    MissingRegion,          // no region A or no region B
    BadSubHeader,           // region B shorter than its sub-header, or sizes that do not add up
    BadCompressedChecksum,
    AppTooLarge,            // the sub-header claims more than kMaxApp
    BadStream,              // not a zlib stream, or one that ends early or runs past the claimed size
    BadAppChecksum,
};

std::string_view describe(Error e);

struct Section {
    uint16_t id = 0;
    uint8_t major = 0, minor = 0;
    uint32_t offset = 0;  // in the file
    uint32_t length = 0;
    uint32_t adler = 0;
};

struct SubHeader {
    uint16_t version = 0;           // x100: 663 is 6.63
    uint16_t year = 0;
    uint8_t month = 0, day = 0;
    uint32_t entry = 0;             // where the application starts (inside its image, not its base)
    uint32_t inflated_size = 0;
    uint32_t inflated_adler = 0;
    std::string name;
    uint32_t compressed_size = 0;
    uint32_t compressed_adler = 0;
};

struct Image {
    uint32_t preamble_length = 0;
    uint32_t product = 0;
    std::vector<Section> sections;
    Section region_a, region_b;
    SubHeader sub;
    uint32_t stream_offset = 0;  // the zlib stream, in the file

    // The flash's contents: the file after the preamble.
    std::span<const uint8_t> flash(std::span<const uint8_t> file) const {
        return file.subspan(preamble_length);
    }
};

uint32_t adler32(std::span<const uint8_t> bytes);

// How much of region B, as the flash has it, its sub-header says there is, itself included; 0 if that cannot be.
uint32_t application_length(std::span<const uint8_t> region_b);

Error parse(std::span<const uint8_t> file, Image* image);
Error inflate_app(const Image& image, std::span<const uint8_t> file, std::vector<uint8_t>* app);

}  // namespace sim::firmware::timg
