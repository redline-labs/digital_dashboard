// The M95160-W by its pins, and on the queued SPI.
#include <cstdint>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "hand_clock.h"
#include "mcore/machine.h"
#include "mctest/test.h"
#include "mk60e5/board/eeprom.h"
#include "sc560002/map.h"
#include "sc560002/qspi.h"

using namespace sim;
using namespace sim::mk60e5;
using Bytes = std::vector<uint8_t>;

namespace {

constexpr uint8_t kWrsr = 0x01, kWrite = 0x02, kRead = 0x03, kWrdi = 0x04, kRdsr = 0x05, kWren = 0x06;
constexpr uint8_t kWip = 0x01, kWel = 0x02;

struct Chip {
    Eeprom ee;

    // One select.
    Bytes transact(const Bytes& out) {
        Bytes in;
        ee.begin();
        for (const uint8_t byte : out) {
            in.push_back(uint8_t(ee.xfer(byte, 8)));
        }
        ee.end();
        return in;
    }
    uint32_t status() {
        return transact({kRdsr, 0})[1];
    }
    void write(uint16_t address, const Bytes& data, bool enable = true) {
        if (enable) {
            transact({kWren});
        }
        Bytes out{kWrite, uint8_t(address >> 8), uint8_t(address)};
        out.insert(out.end(), data.begin(), data.end());
        transact(out);
    }
    Bytes read(uint16_t address, size_t count) {
        Bytes out{kRead, uint8_t(address >> 8), uint8_t(address)};
        out.resize(3 + count);
        const Bytes in = transact(out);
        return {in.begin() + 3, in.end()};
    }
};

// With time: a write takes 5 ms.
struct TimedChip : test::HandClock, Chip {
    TimedChip() {
        ee.connect_clock(clock());
    }
    void finish_cycle() {
        wait_ms(5);
        ee.settle(now);
    }
};

}  // namespace

TEST(write_enable_latch) {
    Chip chip;
    chip.ee.begin();
    chip.ee.xfer(kWren, 8);
    CHECK_EQ(chip.ee.status(0), 0u);  // not before the select rises
    chip.ee.end();
    CHECK_EQ(chip.status(), uint32_t(kWel));
    chip.transact({kWrdi, 0});  // not at its end
    CHECK_EQ(chip.status(), uint32_t(kWel));
    chip.transact({kWrdi});
    CHECK_EQ(chip.status(), 0u);
    chip.transact({kWren, 0});
    CHECK_EQ(chip.status(), 0u);
    chip.write(0x10, {0x42}, false);
    CHECK_EQ(chip.read(0x10, 1)[0], 0xFFu);
    chip.transact({kWrsr, 0x0C});
    CHECK_EQ(chip.status(), 0u);
    CHECK_EQ(chip.ee.counts().refused_wel, 2u);
}

TEST(write_cycle) {
    TimedChip chip;
    chip.write(0x0123, {0xAA, 0x55});
    CHECK_EQ(chip.status(), uint32_t(kWip | kWel));
    CHECK_EQ(chip.read(0x0123, 1)[0], 0xFFu);  // not answered
    CHECK_EQ(chip.ee.counts().ignored_busy, 1u);
    CHECK_EQ(chip.ee.reads(), 0u);
    chip.transact({kWrdi});
    chip.wait_ms(4.9);
    CHECK_EQ(chip.status(), uint32_t(kWip | kWel));
    CHECK_EQ(chip.ee.cells()[0x123], 0xFFu);
    chip.wait_ms(0.1);
    CHECK_EQ(chip.status(), 0u);
    CHECK(chip.read(0x0123, 2) == Bytes({0xAA, 0x55}));
    CHECK_EQ(chip.ee.reads(), 2u);

    chip.ee.set_write_cycle_s(0.00255);
    chip.write(0x0123, {0x01});
    chip.wait_ms(2.5);
    CHECK_EQ(chip.status(), uint32_t(kWip | kWel));
    chip.wait_ms(0.1);
    CHECK_EQ(chip.status(), 0u);
}

TEST(cycle_starts_when_the_select_rises) {
    TimedChip chip;
    chip.transact({kWren});
    uint64_t start = 0;
    uint64_t end = 0;
    std::vector<std::optional<uint32_t>> addresses;
    chip.ee.on_cycle = [&](uint64_t from, uint64_t to, std::optional<uint32_t> address) {
        start = from;
        end = to;
        addresses.push_back(address);
    };
    chip.ee.begin();
    for (const uint8_t byte : Bytes{0x02, 0x0D, 0x13, 0xA0, 0xA1}) {
        chip.ee.xfer(byte, 8);
    }
    chip.ee.select_rises_at(1000);
    chip.ee.end();
    CHECK_EQ(start, 1000u);
    CHECK_EQ(end, 1000 + chip.ticks(5));
    chip.now = end - 1;
    CHECK_EQ(chip.status(), uint32_t(kWip | kWel));
    chip.now = end;
    chip.transact({kWren});
    chip.transact({kWrsr, 0x04});
    CHECK_EQ(start, chip.now);  // the time told is of its own select only
    chip.ee.settle(start + chip.ticks(5));
    chip.ee.begin();
    chip.ee.xfer(kRdsr, 8);
    chip.ee.select_rises_at(start + chip.ticks(100));
    chip.ee.end();
    chip.now = start + chip.ticks(6);
    chip.transact({kWren});
    chip.transact({kWrsr, 0x00});
    CHECK_EQ(start, chip.now);
    CHECK(addresses == std::vector<std::optional<uint32_t>>({0x513, std::nullopt, std::nullopt}));
}

TEST(addresses_and_pages) {
    Chip chip;
    chip.write(0xF923, {0x5A});  // bits 15:11 mean nothing
    CHECK_EQ(chip.ee.cells()[0x123], 0x5Au);
    CHECK_EQ(chip.read(0x0923, 1)[0], 0x5Au);
    chip.write(0x013F, {1, 2});  // rolls over within its 32 bytes
    chip.write(0x012F, {3, 4});
    CHECK_EQ(chip.ee.cells()[0x13F], 1u);
    CHECK_EQ(chip.ee.cells()[0x120], 2u);
    CHECK_EQ(chip.ee.cells()[0x12F], 3u);
    CHECK_EQ(chip.ee.cells()[0x130], 4u);
    chip.ee.set_cell(0x000, 0x77);
    chip.ee.set_cell(0x7FF, 0x66);
    CHECK(chip.read(0x07FF, 2) == Bytes({0x66, 0x77}));  // a read runs on through the array

    // more than a page: the last byte for each place stays
    Bytes long_write(34);
    std::iota(long_write.begin(), long_write.end(), uint8_t(0));
    chip.write(0x0205, long_write);
    CHECK_EQ(chip.ee.cells()[0x205], 32u);
    CHECK_EQ(chip.ee.cells()[0x206], 33u);
    CHECK_EQ(chip.ee.cells()[0x207], 2u);
    CHECK_EQ(chip.ee.cells()[0x204], 31u);
    CHECK_EQ(chip.ee.cells()[0x220], 0xFFu);
}

TEST(select_has_to_rise_at_the_end_of_the_instruction) {
    Chip chip;
    chip.transact({kWren});
    chip.transact({kWrsr, 0x0C, 0x00});
    chip.transact({kWrsr});
    chip.transact({kWrite, 0x00, 0x40});
    chip.ee.begin();
    for (const uint8_t byte : Bytes{0x02, 0x00, 0x40, 0xA5}) {
        chip.ee.xfer(byte, 8);
    }
    chip.ee.xfer(0x0F, 4);
    chip.ee.end();
    CHECK_EQ(chip.ee.counts().cycles, 0u);
    CHECK_EQ(chip.ee.cells()[0x40], 0xFFu);
    CHECK_EQ(chip.status(), uint32_t(kWel));
    chip.transact({kWrsr, 0x0C});
    CHECK_EQ(chip.status(), 0x0Cu);
}

TEST(protection) {
    Chip chip;
    using Area = std::pair<uint8_t, uint32_t>;
    for (const auto& [bits, from] : {Area{0x00, 0x800}, {0x04, 0x600}, {0x08, 0x400}, {0x0C, 0}}) {
        chip.ee.set_status_nv(bits);
        CHECK_EQ(chip.ee.protected_from(), from);
        if (from < 0x800) {
            chip.write(uint16_t(from), {0x11});
            CHECK_EQ(chip.ee.cells()[from], 0xFFu);
            CHECK_EQ(chip.status(), uint32_t(bits | kWel));  // refused, the latch stays
        }
        if (from > 0) {
            chip.write(uint16_t(from - 1), {0x22});
            CHECK_EQ(chip.ee.cells()[from - 1], 0x22u);
        }
    }
    CHECK_EQ(chip.ee.counts().refused_protect, 3u);

    // /W low and SRWD: the status register is locked
    chip.ee.set_status_nv(0x80);
    chip.ee.set_wp_pin(false);
    chip.transact({kWren});
    chip.transact({kWrsr, 0x00});
    CHECK_EQ(chip.status(), 0x82u);
    CHECK_EQ(chip.ee.counts().wrsr, 0u);
    chip.ee.set_wp_pin(true);
    chip.transact({kWrsr, 0xFF});
    CHECK_EQ(chip.status(), 0x8Cu);  // only the non-volatile bits
    CHECK_EQ(chip.ee.counts().wrsr, 1u);
    chip.ee.set_status_nv(0);
    chip.ee.set_wp_pin(false);  // without SRWD the pin does nothing
    chip.transact({kWren});
    chip.transact({kWrsr, 0x04});
    CHECK_EQ(chip.status(), 0x04u);
}

TEST(status_write_takes_a_cycle) {
    TimedChip chip;
    chip.transact({kWren});
    chip.transact({kWrsr, 0x0C});
    CHECK_EQ(chip.status(), uint32_t(kWip | kWel));
    chip.wait_ms(5);
    CHECK_EQ(chip.status(), 0x0Cu);
}

// 4 bytes over 0x11: the cells after a cut at each share of the cycle.
TEST(power_lost_in_a_write) {
    struct Case {
        double ms;
        Bytes cells;
    };
    for (const Case& c : {Case{0, {0x11, 0x11, 0x11, 0x11}}, Case{1, {0, 0, 0x11, 0x11}}, Case{2.4, {0, 0, 0, 0}},
                          Case{2.5, {0, 0, 0, 0}}, Case{3.75, {0xA0, 0xA1, 0, 0}}, Case{4.9, {0xA0, 0xA1, 0xA2, 0}},
                          Case{5, {0xA0, 0xA1, 0xA2, 0xA3}}}) {
        TimedChip chip;
        for (const uint32_t address : {0x5Eu, 0x5Fu, 0x40u, 0x41u}) {  // the page rolls over
            chip.ee.set_cell(address, 0x11);
        }
        chip.write(0x5E, {0xA0, 0xA1, 0xA2, 0xA3});
        chip.wait_ms(c.ms);
        chip.ee.on_power(false, chip.now);
        chip.ee.on_power(true, chip.now);
        const auto& cells = chip.ee.cells();
        CHECK(Bytes({cells[0x5E], cells[0x5F], cells[0x40], cells[0x41]}) == c.cells);
        CHECK_EQ(chip.ee.counts().cut, c.ms < 5 ? 1u : 0u);
        CHECK_EQ(chip.status(), 0u);
    }
}

TEST(power_lost_otherwise) {
    TimedChip chip;
    chip.transact({kWren});
    chip.ee.on_power(false, chip.now);
    chip.ee.on_power(true, chip.now);
    CHECK_EQ(chip.status(), 0u);
    CHECK_EQ(chip.ee.counts().cut, 0u);
    chip.transact({kWren});
    chip.transact({kWrsr, 0x0C});
    chip.wait_ms(4);
    chip.ee.on_power(false, chip.now);
    chip.ee.on_power(true, chip.now);
    CHECK_EQ(chip.status(), 0u);  // a status write is lost
    CHECK_EQ(chip.ee.counts().cut, 1u);

    // at a time before the select rose, which was told ahead
    chip.now = 1000;
    chip.transact({kWren});
    chip.ee.begin();
    for (const uint8_t byte : Bytes{0x02, 0x00, 0x00, 0xA5}) {
        chip.ee.xfer(byte, 8);
    }
    chip.ee.select_rises_at(5000);
    chip.ee.end();
    chip.ee.power_fail(1500);
    CHECK_EQ(chip.ee.cells()[0], 0xFFu);
    chip.ee.set_write_cycle_s(0);  // a cycle of no length is whole
    chip.transact({kWren});
    chip.ee.begin();
    for (const uint8_t byte : Bytes{0x02, 0x00, 0x00, 0xA5}) {
        chip.ee.xfer(byte, 8);
    }
    chip.ee.select_rises_at(5000);
    chip.ee.end();
    chip.ee.power_fail(1500);
    CHECK_EQ(chip.ee.cells()[0], 0xA5u);
}

TEST(cycle_that_never_ends) {
    TimedChip chip;
    chip.ee.set_stuck_from(0.1);
    chip.write(0x40, {0x5A});
    chip.wait_ms(6);
    CHECK_EQ(chip.status(), 0u);  // before its time
    chip.at_ms(98);
    chip.write(0x42, {1, 2, 3, 4});
    chip.at_ms(101);
    CHECK_EQ(chip.status(), uint32_t(kWip | kWel));  // caught in its cycle
    chip.at_ms(1000);
    CHECK_EQ(chip.status(), uint32_t(kWip | kWel));
    chip.ee.power_fail(chip.now);  // half programmed
    CHECK_EQ(chip.ee.cells()[0x43], 2u);
    CHECK_EQ(chip.ee.cells()[0x44], 0u);
    chip.write(0x40, {0x11});  // from its start
    chip.at_ms(2000);
    CHECK_EQ(chip.status(), uint32_t(kWip | kWel));
}

TEST(commands_reported) {
    TimedChip chip;
    std::vector<std::string> seen;
    chip.ee.on_command = [&seen](uint8_t op, uint32_t address, const uint8_t* data, int n, const char* outcome) {
        std::string line = std::to_string(op) + " " + std::to_string(address);
        for (const uint8_t byte : std::vector<uint8_t>(data, data + n)) {
            line += " " + std::to_string(byte);
        }
        seen.push_back(line + " " + outcome);
    };
    chip.write(0x10, {1, 2}, false);
    chip.write(0x810, {1, 2});
    chip.write(0x20, {3});  // in the cycle, as its WREN
    chip.finish_cycle();
    chip.transact({kWren, 0});
    chip.transact({kWren});
    chip.transact({kWrite, 0x00, 0x30});
    chip.ee.set_status_nv(0x0C);
    chip.write(0x30, {4});
    chip.transact({kWrsr, 0x00});
    chip.read(0x10, 1);
    chip.status();
    chip.transact({0x9F, 0});  // unknown
    chip.transact({});
    CHECK(seen ==
          std::vector<std::string>({"2 16 1 2 nowel", "6 0 ok", "2 16 1 2 ok", "6 0 busy", "2 32 3 busy", "6 0 framing",
                                    "6 0 ok", "2 48 nodata", "6 0 ok", "2 48 4 protect", "1 0 0 ok"}));
}

TEST(unknown_instruction_gets_no_answer) {
    Chip chip;
    CHECK(chip.transact({0x9F, 0, 0}) == Bytes({0xFF, 0xFF, 0xFF}));
    CHECK_EQ(chip.status(), 0u);
}

TEST(image) {
    Chip chip;
    chip.ee.set_cells(Bytes({1, 2}));
    CHECK_EQ(chip.ee.cells()[1], 2u);
    CHECK_EQ(chip.ee.cells()[2], 0xFFu);
    chip.ee.set_cells(Bytes(3000, 7));
    CHECK_EQ(chip.ee.cells().size(), 0x800u);
    CHECK_EQ(chip.ee.cells().back(), 7u);
}

TEST(snapshot_in_a_cycle) {
    TimedChip chip;
    chip.ee.set_status_nv(0x80);
    chip.ee.set_wp_pin(false);
    chip.ee.set_cell(5, 0x33);
    chip.read(0, 3);
    chip.write(0x40, {0x5A, 0x5B});
    std::vector<uint8_t> saved;
    chip.ee.save(saved);

    TimedChip copy;
    const uint8_t* in = saved.data();
    copy.ee.load(in);
    CHECK(in == saved.data() + saved.size());
    CHECK_EQ(copy.ee.cells()[5], 0x33u);
    CHECK_EQ(copy.ee.reads(), 3u);
    CHECK_EQ(copy.ee.counts().writes, 2u);
    CHECK_EQ(copy.status(), 0x83u);
    copy.wait_ms(5);
    CHECK_EQ(copy.status(), 0x80u);
    CHECK_EQ(copy.ee.cells()[0x41], 0x5Bu);
    copy.transact({kWren});
    saved.clear();
    copy.ee.save(saved);
    in = saved.data();
    chip.ee.load(in);
    CHECK_EQ(chip.status(), 0x82u);  // the latch
    copy.transact({kWrsr, 0});
    CHECK_EQ(copy.ee.counts().refused_protect, 1u);  // the /W pin
}

// ------------------------------------------------------------------------------------------------ on the queued SPI

namespace {

struct Board {
    mcore::Machine machine;
    std::shared_ptr<sc560002::Qspi> qspi = std::make_shared<sc560002::Qspi>();
    std::shared_ptr<Eeprom> ee = std::make_shared<Eeprom>();

    Board() {
        ee->connect_clock(machine.clock());
        qspi->attach(2, ee);
        machine.add(qspi, sc560002::Qspi::placement(sc560002::map::kQspi));
        write(0x00, 0xC000);
    }
    void write(uint32_t offset, uint32_t value, unsigned size = 2) {
        machine.mem.write(sc560002::map::kQspi + offset, size, value);
    }
    uint32_t read(uint32_t offset) {
        return machine.mem.read(sc560002::map::kQspi + offset, 2);
    }
    void start(const Bytes& out) {
        for (uint32_t i = 0; i < out.size(); i++) {
            write(0x400 + 2 * i, out[i]);
            write(0x480 + 4 * i, 0x0008'00FD | (i + 1 < out.size() ? 0x8000'0000 : 0), 4);
        }
        write(0x0C, uint32_t(out.size() - 1));
        write(0x10, 0x0B00);
        write(0x08, 0x8200);
    }
    Bytes transact(const Bytes& out) {
        start(out);
        machine.set_time(machine.now() + machine.cfg.tick_hz / 1000);
        CHECK((read(0x10) & 0x200) != 0);
        Bytes in;
        for (uint32_t i = 0; i < out.size(); i++) {
            in.push_back(uint8_t(read(0x440 + 2 * i)));
        }
        return in;
    }
};

}  // namespace

TEST(through_the_queued_spi) {
    Board board;
    board.transact({kWren});
    board.transact({kWrite, 0x01, 0x23, 0xAA, 0x55});
    CHECK_EQ(board.transact({kRdsr, 0})[1], 0x03u);
    board.machine.set_time(board.machine.now() + board.machine.cfg.tick_hz / 200);
    const Bytes in = board.transact({kRead, 0x01, 0x23, 0, 0});
    CHECK_EQ(in[3], 0xAAu);
    CHECK_EQ(in[4], 0x55u);
    CHECK_EQ(board.transact({kRdsr, 0})[1], 0u);
}

// Not when the queue starts.
TEST(cycle_starts_at_the_end_of_the_queue) {
    Board board;
    uint64_t cycle_start = 0;
    board.ee->on_cycle = [&](uint64_t start, uint64_t, std::optional<uint32_t>) { cycle_start = start; };
    board.transact({kWren});
    const uint64_t queue_start = board.machine.now();
    board.start({kWrite, 0x01, 0x23, 0xAA, 0x55});
    uint64_t queue_end = 0;  // the last change of the status
    for (uint64_t next = 0; (next = board.qspi->read_stable_until(0x10, 2)) != kNever;) {
        queue_end = next;
        board.machine.set_time(next);
        board.read(0x10);
    }
    CHECK(queue_end > queue_start);
    CHECK_EQ(cycle_start, queue_end);
}
