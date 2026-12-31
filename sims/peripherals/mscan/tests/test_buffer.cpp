// The message buffer against bytes worked out from the identifier register tables of the MC9S12P reference manual, and
// the filters, the bit timing and the order of transmission.
#include <initializer_list>
#include <vector>

#include "mctest/test.h"
#include "mscan/buffer.h"

using namespace sim;
using namespace sim::mscan;
using common::CanFrame;

namespace {

CanFrame standard(uint32_t id, bool rtr = false) {
    CanFrame f;
    f.id = id;
    f.isRTR = rtr;
    f.len = 8;
    return f;
}
CanFrame extended(uint32_t id, bool rtr = false) {
    CanFrame f = standard(id, rtr);
    f.isExtended = true;
    return f;
}
std::optional<uint8_t> hit(const CanFrame& f, FilterMode mode, std::vector<uint8_t> accept, std::vector<uint8_t> mask) {
    return filter_hit(f, mode, accept, mask);
}

}  // namespace

TEST(identifier_registers_of_a_standard_frame) {
    CHECK(encode_id(standard(0x0F0)) == (IdBytes{0x1E, 0x00, 0, 0}));
    CHECK(encode_id(standard(0x7FF, true)) == (IdBytes{0xFF, 0xF0, 0, 0}));
}

TEST(identifier_registers_of_an_extended_frame) {
    // ID28-21, ID20-18 SRR IDE ID17-15, ID14-7, ID6-0 RTR
    CHECK(encode_id(extended(1u << 28)) == (IdBytes{0x80, 0x18, 0, 0}));
    CHECK(encode_id(extended(1u << 18)) == (IdBytes{0x00, 0x38, 0, 0}));
    CHECK(encode_id(extended(1u << 15)) == (IdBytes{0x00, 0x19, 0, 0}));
    CHECK(encode_id(extended(1u << 14)) == (IdBytes{0x00, 0x18, 0x80, 0}));
    CHECK(encode_id(extended(1, true)) == (IdBytes{0x00, 0x18, 0, 0x03}));
}

TEST(every_identifier_bit_comes_back) {
    for (uint32_t bit = 0; bit < 29; bit++) {
        for (const CanFrame& f : {extended(1u << bit), extended(1u << bit, true), standard((1u << bit) & 0x7FF)}) {
            CanFrame back;
            const IdBytes idr = encode_id(f);
            decode_id(idr, back);
            CHECK_EQ(back.id, f.id);
            CHECK_EQ(back.isExtended, f.isExtended);
            CHECK_EQ(back.isRTR, f.isRTR);
        }
    }
}

TEST(a_length_above_eight_is_eight_bytes) {
    std::array<uint8_t, kBufferBytes> buffer{};
    buffer[kDlr] = 0xFF;
    CHECK_EQ(int(frame_in(buffer).len), 8);
    CanFrame long_one = standard(1);
    long_one.len = 15;
    put_frame(buffer, long_one);
    CHECK_EQ(int(buffer[kDlr]), 8);
}

TEST(two_banks_as_two_32_bit_filters) {
    const std::vector<uint8_t> accept{0x1E, 0x00, 0xAA, 0xAA, 0x80, 0x18, 0x00, 0x00};
    const std::vector<uint8_t> exact(8, 0x00);
    CHECK_EQ(int(hit(standard(0x0F0), FilterMode::Bits32, accept, exact).value_or(99)), 0);  // IDR2, 3 are not compared
    CHECK_EQ(int(hit(extended(1u << 28), FilterMode::Bits32, accept, exact).value_or(99)), 1);
    CHECK(!hit(extended((1u << 28) | 1), FilterMode::Bits32, accept, exact).has_value());
    CHECK(!hit(standard(0x0F1), FilterMode::Bits32, accept, exact).has_value());
}

TEST(the_lowest_filter_that_takes_a_frame_wins) {
    const std::vector<uint8_t> accept{0x00, 0x00, 0x1E, 0x00, 0x1E, 0x00, 0x00, 0x00};
    const std::vector<uint8_t> exact(8, 0x00);
    CHECK_EQ(int(hit(standard(0x0F0), FilterMode::Bits16, accept, exact).value_or(99)), 1);
    CHECK_EQ(int(hit(standard(0x0F0), FilterMode::Bits8, accept, exact).value_or(99)), 2);
    CHECK_EQ(int(hit(standard(0x0F0), FilterMode::Bits8, accept, std::vector<uint8_t>(8, 0xFF)).value_or(99)), 0);
}

TEST(a_closed_filter_takes_nothing) {
    CHECK(!hit(standard(0), FilterMode::Closed, std::vector<uint8_t>(8, 0), std::vector<uint8_t>(8, 0xFF)).has_value());
}

TEST(bit_rates) {
    CHECK_EQ(bit_rate(32'000'000, 0x41, 0x76), 1'000'000u);  // 2 * (1 + 7 + 8)
    CHECK_EQ(bit_rate(16'000'000, 0x01, 0x14), 1'000'000u);  // 2 * (1 + 5 + 2)
    CHECK_EQ(bit_rate(32'000'000, 0x4F, 0x76), 125'000u);
}

TEST(a_frame_on_the_wire) {
    CHECK_EQ(frame_bits(standard(1)), 111u);
    CHECK_EQ(frame_bits(extended(1)), 131u);
    CHECK_EQ(frame_bits(standard(1, true)), 47u);  // a remote frame has a length and no data
}

TEST(the_order_of_transmission) {
    CHECK_EQ(next_to_send(0, {0, 0, 0}), -1);
    CHECK_EQ(next_to_send(0b111, {5, 5, 5}), 0);
    CHECK_EQ(next_to_send(0b111, {5, 5, 4}), 2);
    CHECK_EQ(next_to_send(0b110, {0, 9, 9}), 1);
}
