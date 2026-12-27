#include "timg/timg.h"

#define ZLIB_CONST  // next_in is const
#include <zlib.h>

#include <algorithm>

namespace sim::firmware::timg {

namespace {

uint32_t be32(std::span<const uint8_t> b, size_t at) {
    return uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3];
}
uint16_t be16(std::span<const uint8_t> b, size_t at) {
    return static_cast<uint16_t>(b[at] << 8 | b[at + 1]);
}
uint32_t le32(std::span<const uint8_t> b, size_t at) {
    return uint32_t(b[at]) | uint32_t(b[at + 1]) << 8 | uint32_t(b[at + 2]) << 16 | uint32_t(b[at + 3]) << 24;
}
uint16_t le16(std::span<const uint8_t> b, size_t at) {
    return static_cast<uint16_t>(b[at] | b[at + 1] << 8);
}

constexpr uint32_t kMinPreamble = 0x30;

}  // namespace

std::string_view describe(Error e) {
    switch (e) {
        case Error::None:
            return "ok";
        case Error::Truncated:
            return "truncated";
        case Error::BadMagic:
            return "not a .timg (bad magic)";
        case Error::BadPreambleLength:
            return "bad preamble length";
        case Error::BadPreambleChecksum:
            return "preamble checksum does not match";
        case Error::BadTotalLength:
            return "length field does not match the file";
        case Error::BadSectionTable:
            return "section table outside the preamble";
        case Error::SectionOutsideFile:
            return "a section runs past the end of the file";
        case Error::BadSectionChecksum:
            return "a section's checksum does not match";
        case Error::MissingRegion:
            return "no boot region or no application region";
        case Error::BadSubHeader:
            return "application sub-header inconsistent with its region";
        case Error::BadCompressedChecksum:
            return "compressed application checksum does not match";
        case Error::AppTooLarge:
            return "application claims an implausible size";
        case Error::BadStream:
            return "application is not a zlib stream of the claimed size";
        case Error::BadAppChecksum:
            return "inflated application checksum does not match";
    }
    return "unknown";
}

uint32_t adler32(std::span<const uint8_t> bytes) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < bytes.size();) {
        // 5552 bytes is the most that can be summed before the 32-bit sums must be reduced
        const size_t n = std::min<size_t>(5552, bytes.size() - i);
        for (size_t k = 0; k < n; ++k) {
            a += bytes[i + k];
            b += a;
        }
        a %= 65521;
        b %= 65521;
        i += n;
    }
    return b << 16 | a;
}

Error parse(std::span<const uint8_t> file, Image* image) {
    Image img;
    if (file.size() < kMinPreamble) return Error::Truncated;
    const uint32_t magic = be32(file, 0);
    if (magic != kMagic && magic != kMagicAlternate) return Error::BadMagic;
    img.preamble_length = be32(file, 4);
    if (img.preamble_length < kMinPreamble || img.preamble_length > 0x10000) return Error::BadPreambleLength;
    if (file.size() < img.preamble_length) return Error::Truncated;
    const auto preamble = file.first(img.preamble_length);
    if (adler32(preamble.subspan(0x10)) != be32(file, 8)) return Error::BadPreambleChecksum;
    if (be32(file, 0x24) != file.size()) return Error::BadTotalLength;
    img.product = be32(file, 0x20);

    const uint32_t stride = be16(file, 0x14), count = be16(file, 0x16), table = be32(file, 0x18);
    if (stride < 0x10 || count == 0 || table < kMinPreamble || table > img.preamble_length ||
        uint64_t(stride) * count > img.preamble_length - table) {
        return Error::BadSectionTable;
    }
    uint64_t at = img.preamble_length;
    for (uint32_t k = 0; k < count; ++k) {
        const size_t e = table + size_t(k) * stride;
        Section s{be16(file, e), file[e + 2], file[e + 3], uint32_t(at), be32(file, e + 8), be32(file, e + 0xC)};
        if (at + s.length > file.size()) return Error::SectionOutsideFile;
        if (adler32(file.subspan(s.offset, s.length)) != s.adler) return Error::BadSectionChecksum;
        if (s.id == kRegionA && img.region_a.length == 0) img.region_a = s;
        if (s.id == kRegionB && img.region_b.length == 0) img.region_b = s;
        img.sections.push_back(s);
        at += s.length;
    }
    if (img.region_a.length == 0 || img.region_b.length == 0) return Error::MissingRegion;

    const Section& b = img.region_b;
    if (b.length < kSubHeaderSize) return Error::BadSubHeader;
    const auto sh = file.subspan(b.offset, kSubHeaderSize);
    SubHeader& sub = img.sub;
    sub.version = le16(sh, 0);
    sub.year = le16(sh, 2);
    sub.month = sh[4];
    sub.day = sh[5];
    sub.entry = le32(sh, 8);
    sub.inflated_size = le32(sh, 0xC);
    sub.inflated_adler = le32(sh, 0x10);
    for (size_t i = 0x14; i < 0x1C && sh[i] != 0; ++i) sub.name.push_back(static_cast<char>(sh[i]));
    sub.compressed_size = le32(sh, 0x1C);
    sub.compressed_adler = le32(sh, 0x20);
    if (sub.compressed_size != b.length - kSubHeaderSize) return Error::BadSubHeader;
    if (sub.inflated_size == 0 || sub.inflated_size > kMaxApp) return Error::AppTooLarge;
    img.stream_offset = b.offset + kSubHeaderSize;
    if (adler32(file.subspan(img.stream_offset, sub.compressed_size)) != sub.compressed_adler) {
        return Error::BadCompressedChecksum;
    }
    *image = std::move(img);
    return Error::None;
}

uint32_t application_length(std::span<const uint8_t> region_b) {
    if (region_b.size() < kSubHeaderSize) return 0;
    const uint32_t compressed = le32(region_b, 0x1C);
    return compressed != 0 && compressed <= region_b.size() - kSubHeaderSize ? kSubHeaderSize + compressed : 0;
}

Error inflate_app(const Image& image, std::span<const uint8_t> file, std::vector<uint8_t>* app) {
    const auto in = file.subspan(image.stream_offset, image.sub.compressed_size);
    std::vector<uint8_t> out(image.sub.inflated_size);
    z_stream z{};
    if (inflateInit(&z) != Z_OK) return Error::BadStream;
    z.next_in = in.data();
    z.avail_in = static_cast<uInt>(in.size());
    z.next_out = out.data();
    z.avail_out = static_cast<uInt>(out.size());
    const int r = inflate(&z, Z_FINISH);
    // Z_STREAM_END exactly at the claimed size, with nothing left over; Z_BUF_ERROR means it wanted more room
    // (a stream longer than claimed: refused, never followed) or more input (one that ends early)
    const bool ok = r == Z_STREAM_END && z.avail_out == 0 && z.avail_in == 0;
    inflateEnd(&z);
    if (!ok) return Error::BadStream;
    if (adler32(out) != image.sub.inflated_adler) return Error::BadAppChecksum;
    *app = std::move(out);
    return Error::None;
}

}  // namespace sim::firmware::timg
