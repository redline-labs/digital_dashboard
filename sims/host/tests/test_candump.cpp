// candump text in and out: what a formatted frame reads back as, remote and extended frames, and lines that are not one.
#include "host/candump.h"
#include "mctest/test.h"

using namespace sim::common;

TEST(candump_round_trip) {
    CanFrame f;
    f.id = 0x18A;
    f.len = 3;
    f.data[0] = 0x01;
    f.data[2] = 0xFF;
    CHECK(format_candump(f, 1, 8'000'000, 8'000'000) == "(1.000000) can1 18A#0100FF");
    CanFrame extended;
    extended.id = 0x1234;
    extended.isExtended = true;
    CanFrame remote;
    remote.id = 0x70A;
    remote.isRTR = true;
    remote.len = 1;
    const std::string text = format_candump(f, 1, 0, 1000) + "\n" + format_candump(extended, 0, 500, 1000) + "\n" +
                             format_candump(remote, 0, 250, 1000) + "\n";
    const auto entries = parse_candump(text, 1000, 2.0);
    CHECK_EQ(entries.size(), 3u);
    CHECK_EQ(entries[0].at, 2000u);
    CHECK_EQ(entries[0].bus, 1u);
    CHECK_EQ(entries[0].frame.id, 0x18Au);
    CHECK_EQ(entries[0].frame.len, 3);
    CHECK_EQ(entries[0].frame.data[2], 0xFF);
    CHECK_EQ(entries[1].at, 2250u);  // in the order of time, not of the file
    CHECK(entries[1].frame.isRTR);
    CHECK_EQ(entries[1].frame.len, 1);
    CHECK(entries[2].frame.isExtended);
}

TEST(candump_lines_that_are_no_frame) {
    CHECK(parse_candump("", 1000).empty());
    CHECK(parse_candump("hello\n(1.0) can0\n(1.0) can0 123\n(x) can0 1#00\n", 1000).empty());
    // more data than a frame holds, and an odd digit
    const auto entries = parse_candump("(0.0) can9 1#00112233445566778899\n(0.0) can0 2#123\n(0.0) can0 3#R99\n", 1000);
    CHECK_EQ(entries.size(), 3u);
    CHECK_EQ(entries[0].frame.len, 8);
    CHECK_EQ(entries[1].frame.len, 1);
    CHECK_EQ(entries[2].frame.len, 8);
}
