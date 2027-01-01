// The sense of the driver outputs (registers 0x030 and 0x038): what the nodes read, and when. At 13.5 V, in the order
// of a unit's runs (November 2026).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <tuple>
#include <utility>
#include <vector>

#include "mctest/test.h"
#include "valve_bench.h"

using namespace sim::mk60e5;
using namespace sim::mk60e5::test;

namespace {

constexpr uint32_t kReference = 0x030;
constexpr uint32_t kNode = 0x038;
constexpr uint32_t kMuxWrite = 0x03C;
constexpr uint32_t kOther = 0x248;
constexpr uint32_t kSelections[] = {0, 8, 9, 10, 11, 12, 13, 14, 15};
constexpr int kTolerance = 4;  // between a unit's runs

struct Reading {
    uint32_t node;
    uint32_t reference;
};

struct Bench : AsicBench {
    Bench() {
        close_relay();
        configure_regulators();
        at_ms(10);
    }
    // A selection, a millisecond, and the reference and the node.
    Reading sense(uint32_t selection) {
        write(kNode, selection);
        wait_ms(1);
        const uint32_t reference = select({kReference, 0})[1];
        return {.node = write(kNode, selection), .reference = reference};
    }
    // The replies, each to its own frame; the last frame's is the next select's.
    std::vector<uint32_t> queue(std::initializer_list<uint32_t> frames) {
        std::vector<uint32_t> replies = select(frames);
        replies.erase(replies.begin());
        return replies;
    }
};

bool within(uint32_t value, int lowest, int highest) {
    return int(value) >= lowest && int(value) <= highest;
}

using Replies = std::vector<uint32_t>;

}  // namespace

TEST(nodes_at_rest) {
    Bench bench;
    for (const uint32_t selection : kSelections) {
        const Reading rest = bench.sense(selection);
        CHECK_EQ(rest.node, 10u);
        CHECK_EQ(rest.reference, 1009u);
    }
    bench.write(kNode, 8);
    CHECK_EQ(bench.write(kNode, 8), 1u);  // not converted yet
    bench.asic.on_battery(10);
    CHECK_EQ(bench.sense(8).node, 8u);

    // without reading the reference first
    AsicBench idle;
    idle.at_ms(10);
    CHECK_EQ(idle.read(kReference), 1009u);
    for (const uint32_t selection : kSelections) {
        idle.write(kNode, selection);
        CHECK_EQ(idle.write(kNode, selection), 1u);
        idle.wait_ms(1);
        CHECK_EQ(idle.write(kNode, selection), 0u);
    }
}

TEST(regulated_valve_shows_its_current) {
    Bench bench;
    struct Level {
        uint32_t milliamps;
        int node_low, node_high, reference_low, reference_high;
    };
    for (const Level& level :
         {Level{300, 150, 162, 873, 883}, Level{1000, 508, 512, 524, 541}, Level{1500, 764, 770, 279, 297}}) {
        bench.setpoint(kInletFl, level.milliamps * 51 / 400);
        bench.latch_valves({kInletFl});
        bench.wait_ms(30);
        const Reading reading = bench.sense(11);
        CHECK(within(reading.node, level.node_low, level.node_high));
        CHECK(within(reading.reference, level.reference_low - kTolerance, level.reference_high + kTolerance));
        CHECK_EQ(bench.sense(10).node, 10u);
        CHECK_EQ(bench.sense(9).reference, 1009u);
        bench.latch_valves({});
        bench.setpoint(kInletFl, 0);
        bench.wait_ms(5);
    }
}

TEST(unregulated_outlet_and_idle_inlet_have_no_node) {
    Bench bench;
    for (const int valve : {kOutletFl, kInletFr}) {
        bench.latch_valves({valve});
        for (const uint32_t selection : kSelections) {
            CHECK_EQ(bench.sense(selection).node, 10u);
        }
        bench.latch_valves({});
        bench.wait_ms(30);
    }
}

TEST(suction_valve_without_a_level_rises) {
    Bench bench;
    bench.latch_valves({kFrontHsv});
    bench.wait_ms(2);
    const Reading front = bench.sense(8);
    CHECK(within(front.node, 662, 688));
    CHECK(within(front.reference, 388, 421));
    CHECK_EQ(bench.sense(0).node, 1u);
    CHECK_EQ(bench.sense(0).reference, 0u);
    CHECK_EQ(bench.sense(9).node, 10u);
    bench.latch_valves({});
    bench.wait_ms(30);
    CHECK_EQ(bench.sense(8).node, 10u);
    CHECK_EQ(bench.sense(0).node, 10u);

    bench.latch_valves({kRearHsv});
    bench.wait_ms(1);
    const Reading rear = bench.sense(13);
    CHECK(within(rear.node, 438 - kTolerance, 442 + kTolerance));
    CHECK(within(rear.reference, 623, 642));
}

TEST(suction_valve_settles_at_its_level) {
    Bench bench;
    for (const uint32_t level : {0x0D4u, 0x0E9u}) {
        bench.write(asic_reg::kSuctionLevelFront, level);
        bench.latch_valves({kFrontHsv});
        bench.wait_ms(2);
        const Reading rising = bench.sense(8);
        CHECK(within(rising.node, 662, 688));
        CHECK(within(rising.reference, 388, 421));
        if (level == 0x0E9) {
            CHECK_EQ(bench.sense(0).node, 1u);  // 4 ms: not there yet
            bench.wait_ms(15);
            const Reading held = bench.sense(8);
            CHECK(within(held.node, 934 - kTolerance, 940 + kTolerance));
            CHECK(within(held.reference, 112 - kTolerance, 120 + kTolerance));
        }
        bench.latch_valves({});
        bench.wait_ms(30);
    }

    // a low level is reached within a millisecond, and the unselected mux shows it too
    bench.write(asic_reg::kSuctionLevelFront, 0x035);
    bench.latch_valves({kFrontHsv});
    bench.wait_ms(2);
    const Reading low = bench.sense(8);
    CHECK(within(low.node, 192 - kTolerance, 202 + kTolerance));
    CHECK(within(low.reference, 835 - kTolerance, 849 + kTolerance));
    const Reading unselected = bench.sense(0);
    CHECK(within(unselected.node, 206 - kTolerance, 206 + kTolerance));
    CHECK(within(unselected.reference, 832 - 6, 832 + 6));
}

TEST(level_between_the_measured_ones) {
    Bench bench;
    bench.write(asic_reg::kSuctionLevelFront, 0x08F);  // half way: 572 counts, reached after 2.5 ms
    bench.latch_valves({kFrontHsv});
    bench.wait_ms(4);
    CHECK(within(bench.sense(8).node, 544, 552));
    bench.wait_ms(30);
    CHECK(within(bench.sense(8).node, 571, 573));
}

TEST(reference_hands_the_node_over_once) {
    Bench bench;
    bench.queue({kMuxWrite, 8});
    const auto after_1_ms = [&bench](std::initializer_list<uint32_t> frames) {
        bench.wait_ms(1);
        return bench.queue(frames);
    };
    CHECK(after_1_ms({kReference, kMuxWrite, 8}) == (Replies{1009, 10}));
    CHECK_EQ(after_1_ms({0x050, kMuxWrite, 8})[1], 0u);
    CHECK_EQ(after_1_ms({kMuxWrite, 8})[0], 0u);
    CHECK_EQ(after_1_ms({kReference, kOther, kOther, kMuxWrite, 8})[3], 10u);
    after_1_ms({kReference, kOther});
    CHECK_EQ(after_1_ms({kNode, kOther})[0], 10u);  // in another select
    CHECK(after_1_ms({kReference, kNode, kNode, kNode, kOther}) == (Replies{1009, 10, 0, 0}));
    CHECK(after_1_ms({kReference, kReference, kNode, kOther}) == (Replies{1009, 0, 0}));
    CHECK(after_1_ms({kReference, kMuxWrite, 8, kReference, kNode, kOther}) == (Replies{1009, 10, 0, 0, 1}));
}

// A conversion ends with the converter's own cycle, 143.82 us: between nothing and all of it after the write.
TEST(conversions_end_with_the_free_running_cycle) {
    Bench bench;
    bench.setpoint(kInletFl, 127);
    bench.latch_valves({kInletFl});
    bench.at_ms(40);
    double earliest = 1e9;
    double latest = 0;
    double written_ms = 41.0337;
    for (int trial = 0; trial < 60; trial++, written_ms += 2.0337) {
        bench.at_ms(written_ms - 1.0337);
        bench.queue({kMuxWrite, 0});
        bench.at_ms(written_ms);
        CHECK(bench.queue({kReference, kMuxWrite, 11})[1] <= 10);
        double onset_us = 0;
        for (double us = 0.5; us <= 200 && onset_us == 0; us += 0.5) {
            bench.at_ms(written_ms + us / 1000);
            const Replies replies = bench.queue({kReference, kMuxWrite, 11});
            if (replies[0] != 0) {
                CHECK(within(replies[0], 501, 559));
                CHECK(within(replies[1], 504, 512));
                onset_us = us;
            } else {
                CHECK_EQ(replies[1], 1u);
            }
            bench.at_ms(written_ms);  // the next trial is after the same write
            bench.queue({kMuxWrite, 11});
        }
        CHECK(onset_us > 0 && onset_us <= 144);
        earliest = std::min(earliest, onset_us);
        latest = std::max(latest, onset_us);
    }
    CHECK(earliest < 20);
    CHECK(latest > 125);

    // a read of the reference begins one too
    bench.wait_ms(2);
    bench.queue({kReference, kNode, kOther});
    CHECK(bench.queue({kReference, kNode, kOther}) == (Replies{0, 0}));
    bench.wait_ms(0.144);
    const Replies again = bench.queue({kReference, kNode, kOther});
    CHECK(within(again[0], 501, 559));
    CHECK(within(again[1], 504, 512));
}

// From the start of a suction valve's rise to its level no conversion ends that a read of the reference began; one that
// a write of the mux began does.
TEST(no_cycle_ends_on_a_rising_suction_valve) {
    Bench bench;
    bench.write(asic_reg::kSuctionLevelFront, 0x0E9);  // reached after 5.5 ms
    bench.write(kNode, 8);
    bench.wait_ms(1);
    CHECK_EQ(bench.read(kReference), 1009u);
    bench.wait_ms(1);
    bench.latch_valves({kFrontHsv});
    bench.wait_ms(2);
    CHECK(bench.queue({kReference, kNode, kOther}) == (Replies{1009, 10}));  // from before the rise
    bench.wait_ms(2);
    CHECK(bench.queue({kReference, kNode, kOther}) == (Replies{0, 0}));
    bench.write(kNode, 8);
    bench.wait_ms(0.5);
    const Replies risen = bench.queue({kReference, kNode, kOther});
    CHECK(within(risen[0], 150, 250));
    CHECK(within(risen[1], 860, 932));
    bench.wait_ms(3);
    const Replies held = bench.queue({kReference, kNode, kOther});  // after the level: cycles end again
    CHECK(within(held[0], 20, 130));
    CHECK(within(held[1], 932, 1023));

    // without a level it never ends
    AsicBench endless;
    endless.close_relay();
    endless.write(kNode, 13);
    endless.wait_ms(1);
    endless.read(kReference);
    endless.wait_ms(1);
    endless.latch_valves({kRearHsv});
    endless.wait_ms(1);
    CHECK_EQ(endless.read(kReference), 1009u);
    endless.wait_ms(50);
    CHECK_EQ(endless.read(kReference), 0u);
}

// The data frame of a write that repeats the selection reads a share of a suction valve's node, its address the whole.
TEST(rewritten_mux_reads_a_share) {
    Bench bench;
    bench.write(asic_reg::kSuctionLevelFront, 0x0E9);
    bench.write(kNode, 8);
    bench.latch_valves({kFrontHsv});
    std::vector<double> shares;  // by the milliseconds since the latch
    for (int ms = 0; ms <= 20; ms++) {
        bench.write(kNode, 8);
        bench.wait_ms(0.2);
        const uint32_t whole = bench.queue({kReference, kNode, kOther})[1];
        bench.write(kNode, 8);
        bench.wait_ms(0.2);
        shares.push_back(double(bench.queue({kReference, kMuxWrite, 8, kOther})[1]) / double(whole));
        bench.wait_ms(0.6);
    }
    const auto share_near = [&shares](size_t ms, double share) { return std::abs(shares[ms] - share) < 0.01; };
    CHECK(share_near(7, 0.50));
    CHECK(share_near(10, 0.81));
    CHECK(share_near(12, 0.92));
    CHECK(share_near(20, 0.905));

    // a selection that is new, or held for long without a write, reads the whole
    bench.write(kNode, 9);
    bench.write(kNode, 8);
    bench.wait_ms(0.2);
    CHECK(within(bench.queue({kReference, kMuxWrite, 8, kOther})[1], 930, 940));
    bench.wait_ms(5);
    bench.write(kNode, 8);
    bench.wait_ms(0.2);
    CHECK(within(bench.queue({kReference, kMuxWrite, 8, kOther})[1], 930, 940));
}

// Released, the node stays for the rest of the millisecond; then it is at rest.
TEST(released_suction_valve) {
    Bench bench;
    bench.write(asic_reg::kSuctionLevelFront, 0x0E9);
    bench.write(kNode, 8);
    bench.latch_valves({kFrontHsv});
    bench.wait_ms(20);
    bench.latch_valves({});
    bench.wait_ms(0.3);
    CHECK(within(bench.queue({kReference, kNode, kOther})[1], 930, 940));
    bench.wait_ms(0.5);
    CHECK_EQ(bench.queue({kReference, kNode, kOther})[1], 10u);
}

// The rise is the rail's: a level that a weak battery does not reach is never held.
TEST(rise_follows_the_rail) {
    Bench bench;
    sim::common::Net<double> battery{13.5};
    bench.valves.connect_rail(battery);
    battery.set(6.75, bench.now);
    bench.write(asic_reg::kSuctionLevelFront, 0x0D4);
    bench.latch_valves({kFrontHsv});
    bench.wait_ms(2);
    CHECK(within(bench.sense(8).node, 330, 346));
    bench.wait_ms(30);
    CHECK_EQ(bench.sense(8).node, 500u);
    CHECK_EQ(bench.sense(0).node, 1u);
}

TEST(sense_snapshot) {
    Bench original;
    original.queue({kMuxWrite, 8});
    original.wait_ms(1);
    original.queue({kReference, kOther});  // the node is handed over
    AsicBench restored;
    restored.now = original.now;
    reload(original.asic, restored.asic);
    CHECK_EQ(restored.select({kNode, 0})[1], 10u);
    CHECK_EQ(restored.select({kNode, 0})[1], 0u);
}
