// SHA-256 (FIPS 180-4), to tell one firmware from another.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace sim::annotations {

class Sha256 {
   public:
    constexpr void add(std::span<const uint8_t> bytes) {
        for (const uint8_t b : bytes) {
            push(b);
        }
    }
    constexpr void add(std::string_view text) {
        for (const char c : text) {
            push(uint8_t(c));
        }
    }
    // Once, at the end.
    constexpr std::string hex() {
        const uint64_t bits = length_ * 8;
        push(0x80);
        while (length_ % 64 != 56) {
            push(0);
        }
        for (int shift = 56; shift >= 0; shift -= 8) {
            push(uint8_t(bits >> shift));
        }
        std::string out;
        for (const uint32_t word : h_) {
            for (int shift = 28; shift >= 0; shift -= 4) {
                out += "0123456789abcdef"[(word >> shift) & 15];
            }
        }
        return out;
    }

   private:
    static constexpr std::array<uint32_t, 64> kK{
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

    static constexpr uint32_t rotr(uint32_t v, int n) {
        return v >> n | v << (32 - n);
    }
    constexpr void push(uint8_t b) {
        block_[length_++ % 64] = b;
        if (length_ % 64 == 0) {
            compress();
        }
    }
    constexpr void compress() {
        std::array<uint32_t, 64> w{};
        for (size_t t = 0; t < 16; t++) {
            w[t] = uint32_t{block_[4 * t]} << 24 | uint32_t{block_[4 * t + 1]} << 16 | uint32_t{block_[4 * t + 2]} << 8 |
                   block_[4 * t + 3];
        }
        for (size_t t = 16; t < 64; t++) {
            const uint32_t s0 = rotr(w[t - 15], 7) ^ rotr(w[t - 15], 18) ^ w[t - 15] >> 3;
            const uint32_t s1 = rotr(w[t - 2], 17) ^ rotr(w[t - 2], 19) ^ w[t - 2] >> 10;
            w[t] = w[t - 16] + s0 + w[t - 7] + s1;
        }
        auto [a, b, c, d, e, f, g, h] = h_;
        for (size_t t = 0; t < 64; t++) {
            const uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + kK[t] + w[t];
            const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        const std::array<uint32_t, 8> add{a, b, c, d, e, f, g, h};
        for (size_t k = 0; k < 8; k++) {
            h_[k] += add[k];
        }
    }

    std::array<uint32_t, 8> h_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                               0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<uint8_t, 64> block_{};
    uint64_t length_ = 0;
};

// The standard's own examples: one block, and two.
static_assert([] {
    Sha256 s;
    s.add("abc");
    return s.hex() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
}());
static_assert([] {
    Sha256 s;
    s.add("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq");
    return s.hex() == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1";
}());

}  // namespace sim::annotations
