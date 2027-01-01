// The files a unit is programmed with, written here.
#include <cstdint>
#include <format>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <vector>

#include "mcore/assembler.h"
#include "mctest/test.h"
#include "mk60e5/board/flash_file.h"
#include "sc560002/map.h"

using namespace sim;
using namespace sim::mk60e5;
namespace map = sim::sc560002::map;

namespace {

constexpr uint8_t kData = 0x00;
constexpr uint8_t kEnd = 0x01;
constexpr uint8_t kSegment = 0x02;
constexpr uint8_t kLinear = 0x04;
constexpr uint8_t kBlockEnd = 0x10;

std::string record(uint8_t type, uint16_t address, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> bytes{uint8_t(data.size()), uint8_t(address >> 8), uint8_t(address), type};
    bytes.insert(bytes.end(), data.begin(), data.end());
    uint8_t sum = 0;
    std::string line = ":";
    for (const uint8_t byte : bytes) {
        sum = uint8_t(sum + byte);
        line += std::format("{:02X}", byte);
    }
    return line + std::format("{:02X}\r\n", uint8_t(-sum));
}
std::string base(uint16_t high) {
    return record(kLinear, 0, {uint8_t(high >> 8), uint8_t(high)});
}
const std::string kLast = record(kEnd, 0, {});

// The message of the refusal, empty if the file is taken.
std::string refusal(const std::string& text) {
    try {
        parse_flash_text(text, "file");
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "";
}

struct ElfSection {
    uint32_t type = 1;
    uint32_t flags = 2;
    uint32_t address = 0;
    std::vector<uint8_t> data{};
};

// A big-endian ELF whose sections are each in a segment that loads them `moved` bytes from where they run.
std::string elf(const std::vector<ElfSection>& sections, uint32_t moved = 0) {
    constexpr uint32_t kHeader = 0x34;
    constexpr uint32_t kSegmentSize = 0x20;
    constexpr uint32_t kSectionSize = 0x28;
    const auto count = uint32_t(sections.size());
    const uint32_t section_table = kHeader + count * kSegmentSize;
    uint32_t data = section_table + count * kSectionSize;
    std::vector<uint8_t> out(data);
    const auto half = [&out](uint32_t at, uint32_t value) { mcore::store_be16(&out[at], uint16_t(value)); };
    const auto word = [&out](uint32_t at, uint32_t value) { mcore::store_be32(&out[at], value); };
    word(0, 0x7F45'4C46);
    out[4] = 1;
    out[5] = 2;
    word(0x1C, kHeader);
    word(0x20, section_table);
    half(0x2A, kSegmentSize);
    half(0x2C, count);
    half(0x2E, kSectionSize);
    half(0x30, count);
    for (uint32_t k = 0; k < count; k++) {
        const ElfSection& s = sections[k];
        const auto size = uint32_t(s.data.size());
        const uint32_t segment = kHeader + k * kSegmentSize;
        word(segment, 1);
        word(segment + 4, data);
        word(segment + 12, s.address + moved);
        word(segment + 16, size);
        const uint32_t at = section_table + k * kSectionSize;
        word(at + 4, s.type);
        word(at + 8, s.flags);
        word(at + 12, s.address);
        word(at + 16, data);
        word(at + 20, size);
        out.insert(out.end(), s.data.begin(), s.data.end());
        data += size;
    }
    return {out.begin(), out.end()};
}

std::string elf_refusal(const std::string& bytes) {
    try {
        parse_flash_elf(bytes, "file");
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "";
}

}  // namespace

TEST(the_core_sees_the_file_0x8000_lower) {
    const auto images = parse_flash_text("$header\r\n; a remark\r\n" + base(4) + record(kData, 0x8000, {1, 2, 3}) +
                                             record(kBlockEnd, 0x8003, {4}) + kLast,
                                         "file");
    CHECK_EQ(images.flash.size(), size_t{map::kFlashSize});
    CHECK_EQ(mcore::load_be32(&images.flash[0x4'0000]), 0x0102'0304u);
    CHECK_EQ(images.flash[0x3'FFFF], 0xFF);
    CHECK_EQ(images.flash[0x4'0004], 0xFF);
}

TEST(a_segment_address_counts_sixteen_bytes) {
    const auto images =
        parse_flash_text(record(kSegment, 0, {0x10, 0x00}) + record(kData, 0x0005, {7}) + kLast, "file");
    CHECK_EQ(images.flash[0x1'0005 - kFlashFileOffset], 7);
}

TEST(the_data_flash_is_apart) {
    const auto images = parse_flash_text(base(0xDF) + record(kData, 0x8000, {0x42}) + kLast, "file");
    CHECK_EQ(images.data_flash.size(), size_t{0x1'0000});
    CHECK_EQ(images.data_flash[0x8000], 0x42);
    CHECK_EQ(images.data_flash[0], 0xFF);
}

TEST(what_is_not_programmed_is_left_out) {
    const auto images =
        parse_flash_text(record(kData, 0x7FFF, {1, 2}) + base(0xFF) + record(kData, 0, {3}) + kLast, "file");
    CHECK_EQ(images.flash[0], 2);
    CHECK_EQ(images.flash[1], 0xFF);
}

TEST(padding_beyond_the_flash_is_taken_but_data_is_not) {
    const std::string beyond = base(0x18);  // the flash ends at 0x188000 of the file
    CHECK_EQ(refusal(beyond + record(kData, 0x7FFF, {1, 0xFF}) + kLast), "");
    CHECK_EQ(refusal(beyond + record(kData, 0x7FFF, {1, 2}) + kLast),
             "file:2: data at 188000, where the unit has no memory");
}

TEST(one_address_has_one_value) {
    const std::string first = base(1) + record(kData, 0, {5, 6});
    CHECK_EQ(refusal(first + record(kData, 1, {6}) + kLast), "");
    CHECK_EQ(refusal(first + record(kData, 1, {7}) + kLast), "file:3: a second value for 010001");
}

TEST(a_damaged_programming_file_is_refused) {
    const std::string good = record(kData, 0x8000, {1, 2});
    CHECK_EQ(refusal(good), "file: no end record: not a programming file, or cut short");
    CHECK_EQ(refusal(""), "file: no end record: not a programming file, or cut short");
    CHECK_EQ(refusal(":02800000010200\n" + kLast), "file:1: wrong checksum");
    CHECK_EQ(refusal(":0380000001027A\n" + kLast), "file:1: the record has the wrong length");
    CHECK_EQ(refusal(":00\n" + kLast), "file:1: the record has the wrong length");
    CHECK_EQ(refusal(":0280000G01027B\n" + kLast), "file:1: not a hex digit");
    CHECK_EQ(refusal(":0280000001027\n" + kLast), "file:1: not a hex digit");
    CHECK_EQ(refusal(record(0x22, 0, {}) + kLast), "file:1: unknown record type 22");
    CHECK_EQ(refusal(record(kLinear, 0, {1}) + kLast), "file:1: the record has the wrong length");
}

TEST(what_follows_the_end_record_does_not_count) {
    CHECK_EQ(refusal(kLast + ":garbage"), "");
}

TEST(an_elf_is_taken_at_its_load_addresses) {
    const auto images = parse_flash_elf(elf({{.address = 0x4'0000, .data = {1, 2, 3, 4}}}, kFlashFileOffset), "file");
    CHECK_EQ(mcore::load_be32(&images.flash[0x4'0000]), 0x0102'0304u);
}

TEST(only_allocated_sections_with_contents_are_taken) {
    constexpr uint32_t kNoBits = 8;
    const auto images = parse_flash_elf(elf({{.address = 0x1'0000, .data = {1}},
                                             {.flags = 0, .address = 0x1'0001, .data = {2}},
                                             {.type = kNoBits, .address = 0x1'0002, .data = {3}},
                                             {.address = 0xDF'0000, .data = {4}}}),
                                        "file");
    CHECK_EQ(mcore::load_be32(&images.flash[0x1'0000 - kFlashFileOffset]), 0x01FF'FFFFu);
    CHECK_EQ(images.data_flash[0], 4);
}

TEST(a_damaged_elf_is_refused) {
    const std::string good = elf({{.address = 0x1'0000, .data = {1, 2, 3, 4}}});
    CHECK_EQ(elf_refusal(good), "");
    CHECK_EQ(elf_refusal(good.substr(0, good.size() - 1)), "file: the ELF is cut short");
    CHECK_EQ(elf_refusal(good.substr(0, 0x40)), "file: the ELF is cut short");
    std::string little = good;
    little[5] = 1;
    CHECK_EQ(elf_refusal(little), "file: not a big-endian 32-bit ELF");
    CHECK_EQ(elf_refusal(kLast), "file: not a big-endian 32-bit ELF");
}
