// The .timg reader on synthetic containers built here: a good one, then one fault at a time -- truncation at every
// boundary, each magic, length and checksum wrong, a section table that does not fit, a sub-header whose sizes do not
// add up, a stream that is not zlib, one that inflates past its claimed size (a bomb), one that ends early, and a
// wrong application checksum. No vendor image is needed.
#include <zlib.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "mctest/test.h"
#include "timg/timg.h"

using namespace sim::firmware::timg;

namespace {

void be32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    for (size_t i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (24 - 8 * i));
}
void be16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
    b[at] = static_cast<uint8_t>(v >> 8);
    b[at + 1] = static_cast<uint8_t>(v);
}
void le32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    for (size_t i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

std::vector<uint8_t> deflate_bytes(const std::vector<uint8_t>& in) {
    uLongf n = compressBound(static_cast<uLong>(in.size()));
    std::vector<uint8_t> out(n);
    CHECK(compress(out.data(), &n, in.data(), static_cast<uLong>(in.size())) == Z_OK);
    out.resize(n);
    return out;
}

constexpr uint32_t kPreamble = 0x114, kTable = 0x6C, kStride = 0x54;

struct Parts {
    std::vector<uint8_t> region_a = std::vector<uint8_t>(0x1000, 0xA5);
    std::vector<uint8_t> app;
    std::vector<uint8_t> stream;
    uint32_t claimed_size = 0;  // 0: the app's
    uint32_t claimed_adler = 0;  // 0: the app's
};

Parts default_parts() {
    Parts p;
    for (size_t i = 0; i < 100000; ++i) p.app.push_back(static_cast<uint8_t>(i * 7 + (i >> 9)));
    p.stream = deflate_bytes(p.app);
    return p;
}

// Builds the container, every checksum right unless a later edit breaks one.
std::vector<uint8_t> build(const Parts& p) {
    std::vector<uint8_t> sub(kSubHeaderSize, 0);
    sub[0] = 663 & 0xFF;
    sub[1] = 663 >> 8;
    le32(sub, 8, 0x00100840);
    le32(sub, 0xC, p.claimed_size ? p.claimed_size : static_cast<uint32_t>(p.app.size()));
    le32(sub, 0x10, p.claimed_adler ? p.claimed_adler : adler32(p.app));
    std::memcpy(sub.data() + 0x14, "KRYPT_T", 7);
    le32(sub, 0x1C, static_cast<uint32_t>(p.stream.size()));
    le32(sub, 0x20, adler32(p.stream));
    std::vector<uint8_t> region_b = sub;
    region_b.insert(region_b.end(), p.stream.begin(), p.stream.end());

    std::vector<uint8_t> f(kPreamble, 0);
    be32(f, 0, kMagic);
    be32(f, 4, kPreamble);
    be16(f, 0x10, 1);
    be16(f, 0x14, kStride);
    be16(f, 0x16, 2);
    be32(f, 0x18, kTable);
    be32(f, 0x20, 47);
    be16(f, kTable, kRegionA);
    be32(f, kTable + 8, static_cast<uint32_t>(p.region_a.size()));
    be32(f, kTable + 0xC, adler32(p.region_a));
    be16(f, kTable + kStride, kRegionB);
    be32(f, kTable + kStride + 8, static_cast<uint32_t>(region_b.size()));
    be32(f, kTable + kStride + 0xC, adler32(region_b));
    f.insert(f.end(), p.region_a.begin(), p.region_a.end());
    f.insert(f.end(), region_b.begin(), region_b.end());
    be32(f, 0x24, static_cast<uint32_t>(f.size()));
    be32(f, 8, adler32(std::span(f).subspan(0x10, kPreamble - 0x10)));
    return f;
}

// Re-seals the preamble after an edit inside it (so the edit, not the checksum, is what is tested).
void reseal(std::vector<uint8_t>& f) {
    be32(f, 8, adler32(std::span(f).subspan(0x10, kPreamble - 0x10)));
}

Error parse_only(const std::vector<uint8_t>& f) {
    Image img;
    return parse(f, &img);
}

}  // namespace

TEST(timg_adler32_matches_zlib) {
    std::vector<uint8_t> b(100000);
    for (size_t i = 0; i < b.size(); ++i) b[i] = static_cast<uint8_t>(i * 31 + 0xFF);  // long runs of high bytes
    CHECK_EQ(adler32(b), static_cast<uint32_t>(::adler32(1, b.data(), static_cast<uInt>(b.size()))));
    CHECK_EQ(adler32({}), 1u);
}

TEST(timg_good_container) {
    const Parts p = default_parts();
    const auto f = build(p);
    Image img;
    CHECK(parse(f, &img) == Error::None);
    CHECK_EQ(img.preamble_length, kPreamble);
    CHECK_EQ(img.product, 47u);
    CHECK_EQ(img.region_a.offset, kPreamble);
    CHECK_EQ(img.region_b.offset, kPreamble + 0x1000u);
    CHECK_EQ(img.sub.version, 663u);
    CHECK_EQ(img.sub.link_address, 0x00100840u);
    CHECK(img.sub.name == "KRYPT_T");
    CHECK_EQ(img.flash(f).size(), f.size() - kPreamble);
    CHECK_EQ(img.flash(f)[0], 0xA5u);
    std::vector<uint8_t> app;
    CHECK(inflate_app(img, f, &app) == Error::None);
    CHECK(app == p.app);
}

TEST(timg_truncated_anywhere_is_refused) {
    const auto f = build(default_parts());
    // every boundary and a few points inside each part; a cut file fails the length field at least
    for (size_t n : {size_t{0}, size_t{3}, size_t{0x2F}, size_t{0x113}, size_t{0x114}, size_t{0x1113}, size_t{0x1114},
                     size_t{0x1200}, f.size() - 1}) {
        const std::vector<uint8_t> cut(f.begin(), f.begin() + static_cast<long>(n));
        CHECK(parse_only(cut) != Error::None);
    }
    // even with the length field resealed to match, a cut section is refused for running past the file
    std::vector<uint8_t> cut(f.begin(), f.end() - 10);
    be32(cut, 0x24, static_cast<uint32_t>(cut.size()));
    reseal(cut);
    CHECK(parse_only(cut) == Error::SectionOutsideFile);
}

TEST(timg_preamble_faults) {
    const auto good = build(default_parts());
    auto f = good;
    f[0] = 0;
    CHECK(parse_only(f) == Error::BadMagic);
    f = good;
    be32(f, 0, kMagicAlternate);
    CHECK(parse_only(f) == Error::None);
    f = good;
    f[0x30] ^= 1;  // inside the checksummed span
    CHECK(parse_only(f) == Error::BadPreambleChecksum);
    f = good;
    be32(f, 4, 0x10);
    CHECK(parse_only(f) == Error::BadPreambleLength);
    f = good;
    be32(f, 4, 0x7FFFFFFF);
    CHECK(parse_only(f) == Error::BadPreambleLength);
    f = good;
    be32(f, 0x24, static_cast<uint32_t>(f.size() + 1));
    reseal(f);
    CHECK(parse_only(f) == Error::BadTotalLength);
}

TEST(timg_section_table_faults) {
    const auto good = build(default_parts());
    auto f = good;
    be16(f, 0x16, 1000);  // more entries than the preamble holds
    reseal(f);
    CHECK(parse_only(f) == Error::BadSectionTable);
    f = good;
    be16(f, 0x16, 0);
    reseal(f);
    CHECK(parse_only(f) == Error::BadSectionTable);
    f = good;
    be32(f, 0x18, 0xFFFFFFF0);  // table offset past the preamble (and an overflow if added naively)
    reseal(f);
    CHECK(parse_only(f) == Error::BadSectionTable);
    f = good;
    be32(f, kTable + 8, 0xFFFFFFFF);  // region A longer than the file
    reseal(f);
    CHECK(parse_only(f) == Error::SectionOutsideFile);
    f = good;
    f[kPreamble + 5] ^= 1;  // a byte of region A
    CHECK(parse_only(f) == Error::BadSectionChecksum);
    f = good;
    be16(f, kTable + kStride, 7);  // no region B
    reseal(f);
    CHECK(parse_only(f) == Error::MissingRegion);
}

TEST(timg_sub_header_and_stream_faults) {
    const Parts good = default_parts();

    // compressed size that disagrees with the region
    auto f = build(good);
    const size_t sub = kPreamble + good.region_a.size();
    le32(f, sub + 0x1C, static_cast<uint32_t>(good.stream.size() - 1));
    // fix the section checksum so the sub-header is what fails
    be32(f, kTable + kStride + 0xC,
         adler32(std::span(f).subspan(sub, kSubHeaderSize + good.stream.size())));
    reseal(f);
    CHECK(parse_only(f) == Error::BadSubHeader);

    // an implausible inflated size
    Parts huge = good;
    huge.claimed_size = kMaxApp + 1;
    CHECK(parse_only(build(huge)) == Error::AppTooLarge);

    // not zlib at all (checksums all consistent)
    Parts garbage = good;
    garbage.stream.assign(5000, 0x55);
    Image img;
    auto g = build(garbage);
    CHECK(parse(g, &img) == Error::None);
    std::vector<uint8_t> app;
    CHECK(inflate_app(img, g, &app) == Error::BadStream);

    // a bomb: the stream inflates to far more than the sub-header claims -- refused at the claimed size
    Parts bomb = good;
    bomb.app.assign(64u << 20, 0);
    bomb.stream = deflate_bytes(bomb.app);
    bomb.claimed_size = 4096;
    auto b = build(bomb);
    CHECK(parse(b, &img) == Error::None);
    CHECK(inflate_app(img, b, &app) == Error::BadStream);

    // a stream that ends before the claimed size
    Parts shorter = good;
    shorter.claimed_size = static_cast<uint32_t>(good.app.size() + 1);
    auto s = build(shorter);
    CHECK(parse(s, &img) == Error::None);
    CHECK(inflate_app(img, s, &app) == Error::BadStream);

    // the right size, the wrong checksum
    Parts wrong = good;
    wrong.claimed_adler = adler32(good.app) ^ 1;
    auto w = build(wrong);
    CHECK(parse(w, &img) == Error::None);
    CHECK(inflate_app(img, w, &app) == Error::BadAppChecksum);
}
