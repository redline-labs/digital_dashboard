#include "mk60e5/board/flash_file.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "common/files.h"
#include "sc560002/map.h"

namespace sim::mk60e5 {

namespace {

namespace map = sc560002::map;

constexpr uint8_t kErased = 0xFF;
constexpr uint32_t kPage = 0x10000;
constexpr std::string_view kElfMagic =
    "\x7f"
    "ELF";

// The memories, filled by file address.
class Programmer {
   public:
    // `where` names the file and the place in it, for messages.
    void program(uint64_t address, std::span<const uint8_t> bytes, const std::string& where) {
        for (const uint8_t byte : bytes) {
            program(address++, byte, where);
        }
    }
    sc560002::SocImages take() {
        return {.flash = std::move(flash_.cells), .data_flash = std::move(data_flash_.cells)};
    }

   private:
    struct Memory {
        explicit Memory(size_t size) : cells(size, kErased), given(size, false) {
        }
        std::vector<uint8_t> cells;
        std::vector<bool> given;
    };

    void program(uint64_t address, uint8_t byte, const std::string& where) {
        if (address < kFlashFileOffset || (address >= map::kFlashModule && address < map::kFlashModule + kPage)) {
            return;
        }
        if (address >= map::kDataFlash && address < map::kDataFlash + kPage) {
            store(data_flash_, size_t(address - map::kDataFlash), byte, address, where);
        } else if (address - kFlashFileOffset < map::kFlashSize) {
            store(flash_, size_t(address - kFlashFileOffset), byte, address, where);
        } else if (byte != kErased || address >= map::kDataFlash) {  // (a file may pad its last block)
            throw std::runtime_error(std::format("{}: data at {:06X}, where the unit has no memory", where, address));
        }
    }
    static void store(Memory& memory, size_t at, uint8_t byte, uint64_t address, const std::string& where) {
        if (memory.given[at] && memory.cells[at] != byte) {
            throw std::runtime_error(std::format("{}: a second value for {:06X}", where, address));
        }
        memory.cells[at] = byte;
        memory.given[at] = true;
    }

    Memory flash_{map::kFlashSize};
    Memory data_flash_{kPage};
};

// ---- .0pa

enum class RecordType : uint8_t {
    Data = 0x00,
    EndOfFile = 0x01,
    SegmentAddress = 0x02,
    StartSegmentAddress = 0x03,
    LinearAddress = 0x04,
    StartLinearAddress = 0x05,
    LastDataOfBlock = 0x10,
};

// ":", the count of data bytes, the address (2), the type, the data, and a checksum that makes the sum 0.
struct Record {
    uint32_t address = 0;
    RecordType type{};
    std::vector<uint8_t> data{};
};
constexpr size_t kDataAt = 4;
constexpr size_t kOverhead = kDataAt + 1;

std::optional<uint8_t> hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return uint8_t(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return uint8_t(c - 'a' + 10);
    }
    if (c >= 'A' && c <= 'F') {
        return uint8_t(c - 'A' + 10);
    }
    return std::nullopt;
}

Record parse_record(std::string_view line, const std::string& where) {
    const auto fail = [&where](const char* what) { throw std::runtime_error(where + ": " + what); };
    std::vector<uint8_t> bytes;
    uint8_t sum = 0;
    for (size_t at = 1; at < line.size(); at += 2) {
        const std::optional<uint8_t> high = hex_digit(line[at]);
        const std::optional<uint8_t> low = at + 1 < line.size() ? hex_digit(line[at + 1]) : std::nullopt;
        if (!high || !low) {
            fail("not a hex digit");
        }
        bytes.push_back(uint8_t(*high << 4 | *low));
        sum = uint8_t(sum + bytes.back());
    }
    if (bytes.size() < kOverhead || bytes.size() != bytes[0] + kOverhead) {
        fail("the record has the wrong length");
    }
    if (sum != 0) {
        fail("wrong checksum");
    }
    return {.address = uint32_t(bytes[1] << 8 | bytes[2]),
            .type = RecordType(bytes[3]),
            .data = {bytes.begin() + kDataAt, bytes.end() - 1}};
}

std::string_view trimmed(std::string_view line) {
    constexpr std::string_view kSpace = " \t\r";
    const size_t first = line.find_first_not_of(kSpace);
    return first == std::string_view::npos ? std::string_view{}
                                           : line.substr(first, line.find_last_not_of(kSpace) - first + 1);
}

// ---- ELF: 32 bits, big-endian

class ElfFile {
   public:
    ElfFile(std::string_view bytes, const std::string& name) : bytes_(bytes), name_(name) {
        constexpr uint8_t k32Bit = 1;
        constexpr uint8_t kBigEndian = 2;
        if (!bytes.starts_with(kElfMagic) || byte(4) != k32Bit || byte(5) != kBigEndian) {
            throw std::runtime_error(name + ": not a big-endian 32-bit ELF");
        }
    }

    struct Section {
        uint32_t type;
        uint32_t flags;
        uint32_t address;
        uint32_t offset;
        uint32_t size;
    };
    std::vector<Section> sections() const {
        std::vector<Section> out;
        for (size_t k = 0; k < half(0x30); k++) {
            const size_t at = word(0x20) + k * half(0x2E);
            out.push_back({.type = word(at + 4),
                           .flags = word(at + 8),
                           .address = word(at + 12),
                           .offset = word(at + 16),
                           .size = word(at + 20)});
        }
        return out;
    }
    // Where a section is stored, which the segment around it says.
    uint32_t load_address(const Section& section) const {
        constexpr uint32_t kLoad = 1;
        for (size_t k = 0; k < half(0x2C); k++) {
            const size_t at = word(0x1C) + k * half(0x2A);
            const uint32_t offset = word(at + 4);
            const uint32_t size = word(at + 16);
            if (word(at) == kLoad && section.offset >= offset && section.offset - offset < size) {
                return word(at + 12) + (section.offset - offset);
            }
        }
        return section.address;
    }
    std::span<const uint8_t> contents(const Section& section) const {
        check(section.offset, section.size);
        return {reinterpret_cast<const uint8_t*>(bytes_.data()) + section.offset, section.size};
    }

   private:
    void check(size_t at, size_t size) const {
        if (at > bytes_.size() || size > bytes_.size() - at) {
            throw std::runtime_error(name_ + ": the ELF is cut short");
        }
    }
    uint32_t byte(size_t at) const {
        check(at, 1);
        return uint8_t(bytes_[at]);
    }
    uint32_t half(size_t at) const {
        return byte(at) << 8 | byte(at + 1);
    }
    uint32_t word(size_t at) const {
        return half(at) << 16 | half(at + 2);
    }

    std::string_view bytes_;
    const std::string& name_;
};

}  // namespace

sc560002::SocImages parse_flash_text(std::string_view text, const std::string& name) {
    Programmer programmer;
    uint32_t base = 0;
    size_t number = 0;
    bool ended = false;
    while (!text.empty() && !ended) {
        const size_t end = text.find('\n');
        const std::string_view line = trimmed(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        number++;
        if (!line.starts_with(':')) {
            continue;  // the header
        }

        const std::string where = name + ":" + std::to_string(number);
        const Record record = parse_record(line, where);
        const auto address_data = [&]() -> uint32_t {
            if (record.data.size() != 2) {
                throw std::runtime_error(where + ": the record has the wrong length");
            }
            return uint32_t(record.data[0] << 8 | record.data[1]);
        };
        switch (record.type) {
            case RecordType::Data:
            case RecordType::LastDataOfBlock:
                programmer.program(uint64_t{base} + record.address, record.data, where);
                break;
            case RecordType::SegmentAddress: base = address_data() << 4; break;
            case RecordType::LinearAddress: base = address_data() << 16; break;
            case RecordType::EndOfFile: ended = true; break;
            case RecordType::StartSegmentAddress:
            case RecordType::StartLinearAddress: break;
            default: throw std::runtime_error(std::format("{}: unknown record type {:02X}", where, int(record.type)));
        }
    }
    if (!ended) {
        throw std::runtime_error(name + ": no end record: not a programming file, or cut short");
    }
    return programmer.take();
}

sc560002::SocImages parse_flash_elf(std::string_view bytes, const std::string& name) {
    constexpr uint32_t kNoBits = 8;
    constexpr uint32_t kAllocated = 2;
    Programmer programmer;
    const ElfFile elf(bytes, name);
    for (const ElfFile::Section& section : elf.sections()) {
        if ((section.flags & kAllocated) != 0 && section.type != kNoBits && section.size != 0) {
            programmer.program(elf.load_address(section), elf.contents(section), name);
        }
    }
    return programmer.take();
}

bool is_elf_file(const std::filesystem::path& path) {
    return common::read_text_file(path).starts_with(kElfMagic);
}

sc560002::SocImages read_flash_file(const std::filesystem::path& path) {
    const std::string text = common::read_text_file(path);
    if (text.starts_with(kElfMagic)) {
        return parse_flash_elf(text, path.string());
    }
    constexpr std::string_view kStartsOfText = "$;:";
    if (text.size() == map::kFlashSize && !kStartsOfText.contains(text.front())) {
        return {.flash = {text.begin(), text.end()}};
    }
    return parse_flash_text(text, path.string());
}

}  // namespace sim::mk60e5
