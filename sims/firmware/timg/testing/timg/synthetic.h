// A synthetic .timg for tests: a region A of 0xA5 bytes, an application that is a counting pattern, every length and
// checksum right unless a test breaks one on purpose. No vendor image is needed.
#pragma once

#include <zlib.h>

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

#include "timg/timg.h"

namespace sim::firmware::timg::synthetic {

inline void be32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    for (size_t i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (24 - 8 * i));
}
inline void be16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
    b[at] = static_cast<uint8_t>(v >> 8);
    b[at + 1] = static_cast<uint8_t>(v);
}
inline void le32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    for (size_t i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

inline std::vector<uint8_t> deflate_bytes(const std::vector<uint8_t>& in) {
    uLongf n = compressBound(static_cast<uLong>(in.size()));
    std::vector<uint8_t> out(n);
    if (compress(out.data(), &n, in.data(), static_cast<uLong>(in.size())) != Z_OK) {
        throw std::runtime_error("zlib compress failed");
    }
    out.resize(n);
    return out;
}

inline constexpr uint32_t kPreamble = 0x114, kTable = 0x6C, kStride = 0x54;

struct Parts {
    std::vector<uint8_t> region_a = std::vector<uint8_t>(0x1000, 0xA5);
    std::vector<uint8_t> app;
    std::vector<uint8_t> stream;
    uint32_t claimed_size = 0;  // 0: the app's
    uint32_t claimed_adler = 0;  // 0: the app's
};

inline Parts default_parts() {
    Parts p;
    for (size_t i = 0; i < 100000; ++i) p.app.push_back(static_cast<uint8_t>(i * 7 + (i >> 9)));
    p.stream = deflate_bytes(p.app);
    return p;
}

// Builds the container, every checksum right unless a later edit breaks one.
inline std::vector<uint8_t> build(const Parts& p) {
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

}  // namespace sim::firmware::timg::synthetic
