// Frames: their length on the wire, their arbitration, and what the bus may hand a controller.
#include <cstdint>

#include "flexcan/frame.h"
#include "mctest/test.h"

using namespace sim::peripherals::flexcan;

namespace {

constexpr Frame standard(uint32_t id, uint8_t dlc, uint8_t fill = 0) {
    Frame f;
    f.id = id;
    f.dlc = dlc;
    f.data.fill(fill);
    return f;
}
constexpr Frame extended(uint32_t id, uint8_t dlc = 0) {
    Frame f = standard(id, dlc);
    f.extended = true;
    return f;
}
constexpr Frame remote(Frame f) {
    f.remote = true;
    return f;
}

// 34 bits from the start of frame to the CRC, all dominant: a stuff bit after each run of five, six of them. Then the
// CRC and ACK delimiters and the slot, 7 bits of end of frame, 3 of intermission.
constexpr FrameBits kEmpty = frame_bits(Frame{});
static_assert(kEmpty.to_ack_delimiter == 43 && kEmpty.total() == 53);
static_assert(kEmpty.valid_for_receiver() == 49 && kEmpty.valid_for_transmitter() == 50);
// lengths from an independent count of the same rules
static_assert(frame_bits(standard(0x1A0, 8)).total() == 125);
static_assert(frame_bits(standard(0x7FF, 8, 0xFF)).total() == 126);
static_assert(frame_bits(standard(0x0AA, 8, 0x55)).to_crc_field == 83);  // no stuff bit before the CRC
static_assert(frame_bits(standard(0x0AA, 8, 0x55)).total() == 112);

// eight bytes at most go out whatever the DLC says, and none in a remote frame
static_assert(standard(0x1A0, 12).data_bytes() == 8 && remote(standard(0x1A0, 8)).data_bytes() == 0);
static_assert(frame_bits(remote(standard(0x555, 8, 0x55))).to_crc_field < 30);
// an extended frame's arbitration field is 20 bits longer
static_assert(frame_bits(extended(0x0AAAAAAA)).to_crc_field == frame_bits(standard(0x2AA, 0)).to_crc_field + 20);

// the lower key wins: a data frame before the remote frame of its id, a standard before an extended of its base id
static_assert(arbitration_key(standard(0x100, 0)) < arbitration_key(remote(standard(0x100, 0))));
static_assert(arbitration_key(remote(standard(0x100, 0))) < arbitration_key(extended(0x100 << 18)));
static_assert(arbitration_key(extended(0x100 << 18)) < arbitration_key(remote(extended(0x100 << 18))));
static_assert(arbitration_key(remote(extended(0x100 << 18))) < arbitration_key(extended((0x100 << 18) | 1)));
static_assert(arbitration_key(extended(0x11111111)) < arbitration_key(standard(0x445, 0)));

sim::common::CanFrame on_bus(uint32_t id, uint8_t length) {
    sim::common::CanFrame f;
    f.id = id;
    f.len = length;
    f.data.fill(0xA5);
    return f;
}

}  // namespace

TEST(flexcan_frame_survives_the_bus) {
    for (Frame f : {standard(0x7FF, 8, 0x5A), extended(0x1FFFFFFF, 3), remote(standard(0x123, 5))}) {
        const Frame back = from_bus(to_bus(f)).value_or(Frame{});
        CHECK(back.same_message(f));
        CHECK_EQ(back.dlc, f.dlc);
        CHECK_EQ(back.data_bytes(), f.data_bytes());
    }
    CHECK_EQ(to_bus(standard(0x123, 15)).len, 8);
}

TEST(flexcan_frame_refuses_what_no_can20_node_sends) {
    sim::common::CanFrame fd = on_bus(0x123, 8);
    fd.isFD = true;
    CHECK(!from_bus(fd));
    sim::common::CanFrame error = on_bus(0x123, 8);
    error.isError = true;
    CHECK(!from_bus(error));
    CHECK(!from_bus(on_bus(0x800, 8)));  // 12 bits
    sim::common::CanFrame wide = on_bus(0x20000000, 8);
    wide.isExtended = true;
    CHECK(!from_bus(wide));
}

// `len` is any byte, and only eight of the frame's bytes are the controller's to read.
TEST(flexcan_frame_clamps_a_length_above_eight) {
    for (const uint8_t length : {uint8_t{9}, uint8_t{64}, uint8_t{0xC8}, uint8_t{0xFF}}) {
        const Frame f = from_bus(on_bus(0x123, length)).value_or(Frame{});
        CHECK_EQ(f.dlc, 8);
        CHECK_EQ(f.data[7], 0xA5);
    }
    // bytes past the length are not carried
    CHECK_EQ(from_bus(on_bus(0x123, 2)).value_or(Frame{}).data[2], 0);
}
