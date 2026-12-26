// Snapshot I/O: a value comes back as it went, and two equal values give equal bytes whatever lay in memory before them.
#include <array>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <vector>

#include "common/snapshot_io.h"
#include "helpers/can_frame.h"
#include "mctest/test.h"

using namespace sim::common;
using helpers::CanFrame;

namespace {

// A frame with every member set, in memory whose other bytes are all `filler`.
CanFrame frame_over(int filler) {
    CanFrame f;
    std::memset(static_cast<void*>(&f), filler, sizeof f);
    f.id = 0x18DAF110;
    f.len = 5;
    f.isExtended = true;
    f.isFD = true;
    f.isRTR = false;
    f.isBRS = true;
    f.isESI = false;
    f.isError = true;
    f.timestampUs = 0x0123'4567'89AB'CDEF;
    f.data.fill(0);
    f.data[0] = 0x11;
    f.data[63] = 0x99;
    return f;
}

std::vector<uint8_t> bytes_of(const CanFrame& frame) {
    std::vector<uint8_t> out;
    put_value(out, frame);
    return out;
}

struct Padded {
    uint32_t a = 0;
    uint8_t b = 0;
};
struct Whole {
    double a = 0;
    uint32_t b = 0;
    std::array<uint8_t, 4> unused{};
};
template <class T>
concept Snapshotable = requires { std::bool_constant<bytes_all_members<T>()>{}; };
static_assert(Snapshotable<Whole>);
static_assert(!Snapshotable<Padded>);
static_assert(!Snapshotable<std::array<Padded, 2>>);

}  // namespace

TEST(snapshot_a_frame_comes_back_whole) {
    std::vector<uint8_t> bytes = bytes_of(frame_over(0));
    put_value(bytes, uint16_t{0xBEEF});  // what follows is found where it should be
    const uint8_t* p = bytes.data();
    CanFrame f;
    uint16_t next = 0;
    get_value(p, f);
    get_value(p, next);
    CHECK(p == bytes.data() + bytes.size());
    CHECK_EQ(next, 0xBEEF);
    CHECK_EQ(f.id, 0x18DAF110u);
    CHECK_EQ(f.len, 5);
    CHECK(f.isExtended && f.isFD && !f.isRTR && f.isBRS && !f.isESI && f.isError);
    CHECK_EQ(f.timestampUs, 0x0123'4567'89AB'CDEFu);
    CHECK(f.data[0] == 0x11 && f.data[1] == 0 && f.data[63] == 0x99);
}

TEST(snapshot_equal_frames_give_equal_bytes) {
    CHECK(bytes_of(frame_over(0x00)) == bytes_of(frame_over(0xFF)));
}
