// The interrupt controller: which request wins, what its registers hold, when a store reaches the core, and the lanes
// of a register.
#include <cstdint>
#include <vector>

#include "mcore/mpu.h"
#include "mctest/test.h"
#include "sc560002/lanes.h"
#include "timer_bench.h"

using namespace sim;
using namespace sim::sc560002;
using mcore::BadAccessKind;
using mcore::InterruptController;
using sc560002::test::TimerBench;

namespace {

constexpr uint32_t kIcr = map::kIntc + 0x00;
constexpr uint32_t kIsr = map::kIntc + 0x02;
constexpr uint32_t kIfrh = map::kIntc + 0x04;
constexpr uint32_t kIfrl = map::kIntc + 0x08;
constexpr uint32_t kIpr = map::kIntc + 0x0C;
constexpr uint32_t kNier = map::kIntc + 0x10;
constexpr uint32_t kNipnd = map::kIntc + 0x14;
constexpr uint32_t kFier = map::kIntc + 0x18;
constexpr uint32_t kFipnd = map::kIntc + 0x1C;
constexpr uint32_t kPlsr = map::kIntc + 0x40;

constexpr uint32_t kAllLevels = 0xFFFF'FFFF;
constexpr uint32_t kNobody = 0;  // a request's vector

struct Controller : TimerBench {
    // The core sees every store before a read.
    InterruptController::Request settled() {
        read(kIcr, 2);
        return intc->request();
    }
    uint32_t vector() const {
        const InterruptController::Request request = intc->request();
        return request ? request.vector : kNobody;
    }
};

}  // namespace

TEST(highest_level_wins) {
    Controller b;
    b.write(kIcr, 2, 0);
    b.write(kFier, 4, kAllLevels);
    b.write(kPlsr + 44, 1, 28);
    b.write(kPlsr + 19, 1, 0);
    CHECK(!b.settled());
    b.write(kIfrl, 4, 1u << 19);
    CHECK_EQ(b.settled().vector, 32u);
    CHECK(b.intc->request().fast);
    b.intc->set_line(44, true);  // (without a delay)
    CHECK_EQ(b.vector(), 60u);
    CHECK(b.intc->line(44));
    b.intc->set_line(44, false);
    CHECK_EQ(b.vector(), 32u);
    CHECK_EQ(b.read(kIfrl, 4), 1u << 19);
}

// A fast request wins over a normal one of a higher level, and a level that is enabled as both is fast.
TEST(vectors) {
    Controller b;
    CHECK_EQ(b.read(kIcr, 2), 0x8000u);  // autovectored after a reset
    b.write(kPlsr + 5, 1, 1);
    b.write(kPlsr + 40, 1, 9);
    b.write(kIfrl, 4, 1u << 5);
    CHECK(!b.settled());
    b.write(kNier, 4, 1u << 1);
    CHECK_EQ(b.settled().vector, 10u);
    CHECK(!b.intc->request().fast);
    b.write(kFier, 4, 1u << 1);
    CHECK_EQ(b.settled().vector, 11u);
    CHECK(b.intc->request().fast);

    b.write(kNier, 4, 1u << 9);
    b.write(kIfrh, 4, 1u << (40 - 32));
    CHECK_EQ(b.settled().vector, 11u);

    b.write(kIcr, 2, 0x0000);
    CHECK_EQ(b.settled().vector, 32u + 1);
    b.write(kIcr, 2, 0x4000);  // FVE
    CHECK_EQ(b.settled().vector, 64u + 1);
    CHECK_EQ(b.read(kIsr, 2), 0x100u | (64 + 1));
    b.write(kFier, 4, 0);
    CHECK_EQ(b.settled().vector, 32u + 9);
    CHECK(!b.intc->request().fast);
    CHECK_EQ(b.read(kIsr, 2), 0x200u | (32 + 9));
}

// The mask level is masked too. Of the fast requests it masks with MFI, and then no normal one comes at all.
TEST(masking) {
    Controller b;
    b.write(kPlsr + 3, 1, 12);
    b.write(kIfrl, 4, 1u << 3);
    const auto vector_with = [&](uint32_t icr, uint32_t enable) {
        b.write(kNier, 4, 0);
        b.write(kFier, 4, 0);
        b.write(enable, 4, 1u << 12);
        b.write(kIcr, 2, icr);
        const auto request = b.settled();
        return request ? request.vector : kNobody;
    };
    CHECK_EQ(vector_with(0x0000 | 12, kNier), 44u);  // not enabled
    CHECK_EQ(vector_with(0x2000 | 12, kNier), kNobody);
    CHECK_EQ(vector_with(0x2000 | 11, kNier), 44u);
    CHECK_EQ(vector_with(0x2000 | 31, kFier), 44u);
    CHECK_EQ(b.intc->masked_level(), -1);
    CHECK_EQ(vector_with(0x3000 | 12, kFier), kNobody);
    CHECK_EQ(b.intc->masked_level(), 12);
    CHECK_EQ(vector_with(0x3000 | 11, kFier), 44u);
    CHECK_EQ(vector_with(0x3000 | 0, kNier), kNobody);
    CHECK_EQ(vector_with(0x1000 | 31, kNier), 44u);
}

TEST(registers) {
    Controller b;
    b.write(kPlsr + 4, 4, 0xFF02'0304);  // five bits each
    CHECK_EQ(b.read(kPlsr + 4, 4), 0x1F02'0304u);
    CHECK_EQ(b.intc->level_of(4), 31u);
    CHECK_EQ(b.intc->level_of(7), 4u);
    b.write(kIcr, 4, 0xFFFF'FFFF);
    CHECK_EQ(b.read(kIcr, 4), 0xF01F'0000u);  // and ISR is read-only
    CHECK_EQ(b.intc->icr(), 0xF01Fu);
    b.write(kIcr + 1, 1, 0x05);
    CHECK_EQ(b.read(kIcr, 2), 0xF005u);

    b.write(kIfrh, 4, 0xFFFF'FFFF);  // sources to 59
    CHECK_EQ(b.read(kIfrh, 4), 0x0FFF'FFFFu);
    b.write(kIfrh, 4, 0);
    b.intc->set_line(4, true);
    b.intc->set_line(7, true);
    CHECK_EQ(b.read(kIfrl, 4), 0u);  // what is forced, not the lines
    CHECK_EQ(b.read(kIpr, 4), (1u << 31) | (1u << 4));
    b.write(kNier + 3, 1, 0x10);  // a byte and a halfword leave the others
    b.write(kNier, 2, 0x8000);
    CHECK_EQ(b.read(kNier, 4), 0x8000'0010u);
    b.write(kFier, 4, 1u << 31);
    CHECK_EQ(b.read(kNipnd, 4), (1u << 31) | (1u << 4));
    CHECK_EQ(b.read(kFipnd, 4), 1u << 31);
    b.write(kIpr, 4, 0);
    CHECK_EQ(b.read(kIpr, 4), (1u << 31) | (1u << 4));
    CHECK_EQ(b.bad(), 0u);

    b.intc->reset();
    CHECK_EQ(b.read(kIcr, 2), 0x8000u);
    CHECK_EQ(b.read(kNier, 4), 0u);
    CHECK_EQ(b.read(kPlsr + 4, 4), 0u);
    CHECK(!b.intc->line(4));
}

TEST(gaps_between_the_registers) {
    Controller b;
    b.read(kIcr, 4);
    b.read(kFipnd, 4);
    b.read(kPlsr, 4);
    b.write(kPlsr + 56, 4, 0x0102'0304);
    b.write(kPlsr + 59, 1, 0x1F);
    CHECK_EQ(b.read(kPlsr + 59, 1), 0x1Fu);
    CHECK_EQ(b.bad(), 0u);

    CHECK_EQ(b.read(map::kIntc + 0x20, 4), 0u);
    b.write(map::kIntc + 0x3C, 4, 0xFFFF'FFFF);
    CHECK_EQ(b.read(map::kIntc + 0x3C, 4), 0u);
    b.write(kPlsr + 60, 1, 0x1F);  // there are 60 sources
    CHECK_EQ(b.read(kPlsr + 60, 4), 0u);
    b.read(map::kIntc + 0x80, 2);
    b.read(map::kIntc + 0xF000, 1);
    CHECK_EQ(b.bad(BadAccessKind::BeyondRegisters), 7u);
    CHECK_EQ(b.bad(), 7u);
    CHECK_EQ(Intc::placement(0).supervisor.at(0).begin, 0x40u);
    CHECK_EQ(Intc::placement(0).supervisor.at(0).end, 0x7Cu);
}

// ---------------------------------------------------------------------- stores on their way to the core

TEST(store_arrives_later) {
    Controller b;
    b.write(kIcr, 2, 0);
    b.write(kFier, 4, kAllLevels);
    b.settled();
    CHECK_EQ(b.machine.controller_delay(), 2 * b.cycle);
    b.at(100 * b.cycle);
    b.write(kIfrl, 4, 1);
    b.at(101 * b.cycle);
    b.write(kIcr, 2, 0x301D);  // masks it, a cycle later
    CHECK_EQ(b.intc->icr(), 0x301Du);
    CHECK_EQ(b.vector(), kNobody);
    CHECK_EQ(b.intc->next_event(), 102 * b.cycle);
    b.at(102 * b.cycle);
    CHECK_EQ(b.vector(), 32u);
    CHECK_EQ(b.intc->masked_level(), -1);
    CHECK_EQ(b.intc->next_event(), 103 * b.cycle);
    b.at(103 * b.cycle);
    CHECK_EQ(b.vector(), kNobody);
    CHECK_EQ(b.intc->masked_level(), 29);
    CHECK_EQ(b.intc->next_event(), kNever);
}

TEST(read_waits_for_the_stores) {
    Controller b;
    b.write(kFier, 4, kAllLevels);
    b.write(kIfrl, 4, 1);
    CHECK_EQ(b.vector(), kNobody);
    b.read(kIcr, 2);
    CHECK_EQ(b.vector(), 11u);
    CHECK_EQ(b.intc->next_event(), kNever);
}

// Of the stores before it too.
TEST(request_taken_back_is_gone_at_once) {
    Controller b;
    b.write(kFier, 4, kAllLevels);
    b.write(kIfrl, 4, 1);
    b.write(kIcr, 2, 0x3000);
    b.settled();
    b.write(kIcr, 2, 0);
    CHECK_EQ(b.intc->next_event(), b.machine.now() + 2 * b.cycle);
    b.write(kIfrl, 4, 0);
    CHECK_EQ(b.intc->next_event(), kNever);
    b.at(10 * b.cycle);
    CHECK_EQ(b.vector(), kNobody);

    b.write(kIfrl, 4, 1);
    CHECK(b.settled());
    b.write(kIfrl, 4, 0);
    CHECK_EQ(b.vector(), kNobody);
}

// More than the queue holds: the oldest are there early.
TEST(many_stores_at_once) {
    Controller b;
    b.write(kFier, 4, kAllLevels);
    b.write(kIfrl, 4, 1);
    for (uint32_t level = 1; level <= 7; ++level) {
        b.write(kPlsr, 1, level);
    }
    b.settled();
    b.write(kIcr, 2, 0);
    for (uint32_t level = 8; level <= 16; ++level) {
        b.write(kPlsr, 1, level);
    }
    CHECK_EQ(b.vector(), 32u + 8);
    CHECK_EQ(b.read(kPlsr, 1), 16u);
    CHECK_EQ(b.vector(), 32u + 16);
}

// Cached code runs ahead of its stores, unless the MPU has them wait on the controller's page.
TEST(delay_with_the_code_cached) {
    TimerBench b;
    b.machine.add(std::make_shared<mcore::Mpu>(), {.base = mcore::Mpu::kBase, .size = mcore::Mpu::kSize});
    const auto delay = [&] { return b.machine.controller_delay() / b.cycle; };
    const auto region = [&](uint32_t index, uint32_t word0, uint32_t word1) {
        b.write(mcore::Mpu::kBase + 0x200 + 8 * index, 4, word0);
        b.write(mcore::Mpu::kBase + 0x204 + 8 * index, 4, word1);
    };
    CHECK_EQ(delay(), 2u);
    b.machine.cost.write_control(0xFF27);
    CHECK_EQ(delay(), 6u);
    region(0, 0xE0'0001, 0xE0'00D8);
    CHECK_EQ(delay(), 6u);
    b.write(mcore::Mpu::kBase, 4, 1);
    CHECK_EQ(delay(), 2u);
    region(0, 0xE0'0001, 0xE0'0098);
    CHECK_EQ(delay(), 6u);
    region(1, 0xD0'0001, 0xD0'00D8);  // of another page
    CHECK_EQ(delay(), 6u);
}

// A store late in its line comes after the fetch of the next one.
TEST(store_behind_a_line) {
    TimerBench b;
    const auto force_from = [&](uint32_t pc) {
        b.machine.write(kIfrl, 4, 0, pc);
        b.machine.write(kIfrl, 4, 1, pc);
        const uint32_t line = b.intc->store_behind_line();
        return line;
    };
    b.write(kFier, 4, kAllLevels);
    CHECK_EQ(force_from(0x10E), InterruptController::kNoLine);  // uncached
    b.machine.cost.write_control(0xFF27);
    b.read(kIcr, 2);
    CHECK_EQ(force_from(0x108), InterruptController::kNoLine);
    b.read(kIcr, 2);
    CHECK_EQ(force_from(0x10A), 0x11u);

    b.machine.write(kIfrl, 4, 0, 0);
    b.read(kIcr, 2);
    b.at(100 * b.cycle);
    b.machine.write(kIfrl, 4, 1, 0x10E);
    CHECK_EQ(b.intc->store_behind_line(), 0x11u);
    CHECK_EQ(b.intc->next_event(), 106 * b.cycle);
    b.intc->line_fetched(9 * b.cycle);
    CHECK_EQ(b.intc->store_behind_line(), InterruptController::kNoLine);
    CHECK_EQ(b.intc->next_event(), 115 * b.cycle);
}

TEST(controller_snapshot) {
    Controller b;
    b.write(kIcr, 2, 0);
    b.write(kFier, 4, kAllLevels);
    b.write(kPlsr + 7, 1, 7);
    b.settled();
    b.intc->set_line(7, true);
    b.at(50 * b.cycle);
    b.machine.cost.write_control(0xFF27);
    b.machine.write(kIcr, 2, 0x3000 | 9, 0x10E);  // behind a line
    std::vector<uint8_t> saved;
    b.intc->save(saved);

    Controller c;
    c.at(50 * b.cycle);
    const uint8_t* in = saved.data();
    c.intc->load(in);
    CHECK(in == saved.data() + saved.size());
    CHECK(c.intc->line(7));
    CHECK_EQ(c.vector(), 39u);
    CHECK_EQ(c.intc->store_behind_line(), 0x11u);
    CHECK_EQ(c.intc->next_event(), 56 * b.cycle);
    c.at(56 * b.cycle);
    CHECK_EQ(c.vector(), kNobody);
    CHECK_EQ(c.read(kIcr, 2), 0x3009u);
    std::vector<uint8_t> again;
    b.at(56 * b.cycle);
    b.read(kIcr, 2);
    b.intc->save(again);
    std::vector<uint8_t> other;
    c.intc->save(other);
    CHECK(again == other);
}

// ---------------------------------------------------------------------- lanes

TEST(lanes_of_a_register) {
    CHECK_EQ(lane_read(0x1122'3344, 4, 1, 2), 0x2233u);
    CHECK_EQ(lane_write(0x1122'3344, 4, 3, 1, 0xAB), 0x1122'33ABu);
    CHECK_EQ(lane_ones(4, 2, 1, 0xFF), 0x0000'FF00u);
    CHECK_EQ(lane_clear(0xFFFF, 2, 0, 1, 0x01), 0xFEFFu);
    CHECK_EQ(lane_clear(0xFFFF, 2, 1, 1, 0x01), 0xFFFEu);
    CHECK_EQ(lane_clear(0xFFFF, 2, 0, 2, 0x8001), 0x7FFEu);
    CHECK(!mcore::bus_note::has(BadAccessKind::WiderThanRegister));
}

// The register's bytes come first. What lies past it reads 0.
TEST(lanes_past_a_register) {
    CHECK_EQ(lane_read(0xABCD, 2, 0, 4), 0xABCD'0000u);
    CHECK(mcore::bus_note::has(BadAccessKind::WiderThanRegister));
    CHECK_EQ(lane_read(0xABCD, 2, 1, 2), 0xCD00u);
    CHECK_EQ(lane_read(0xABCD, 2, 1, 4), 0xCD00'0000u);
    CHECK_EQ(lane_read(0xABCD, 2, 2, 2), 0u);
    CHECK_EQ(lane_read(0x1122'3344, 4, 2, 4), 0x3344'0000u);
    CHECK_EQ(lane_write(0xABCD, 2, 0, 4, 0x1234'5678), 0x1234u);
    CHECK_EQ(lane_write(0xABCD, 2, 1, 2, 0x1234), 0xAB12u);
    CHECK_EQ(lane_write(0xABCD, 2, 2, 2, 0x1234), 0xABCDu);
    CHECK_EQ(lane_clear(0xFFFF, 2, 1, 2, 0x0180), 0xFFFEu);
    mcore::bus_note::pending = 0;
}
