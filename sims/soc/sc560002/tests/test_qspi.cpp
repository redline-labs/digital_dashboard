// The queued SPI: what goes out to which chip, what the status says while it does, and how long it takes.
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "qspi_bench.h"

using namespace sim;
using namespace sim::sc560002;
using namespace sim::sc560002::test;

// ---------------------------------------------------------------------- frames and selects

// Each entry has its own width, and the words out and in are cut to it. The select stays over the entries with the
// continue bit and is released after the first without; command bit 31 changes nothing.
TEST(qspi_queue_frames_and_selects) {
    LogCapture log;
    QspiBench b;
    b.entry(0, 0x0103, command(2, 8, true));
    b.entry(1, 0x1234, command(2, 16, true) | 0x8000'0000);
    b.entry(2, 0x00AB, command(2, 8, false));
    b.entry(3, 0x03FF, command(2, 10, false));
    b.start(4);

    const auto& seen = b.memory->transactions;
    CHECK_EQ(seen.size(), 2u);
    CHECK_EQ(seen[0].size(), 3u);
    CHECK_EQ(seen[0][0].bits, 8u);
    CHECK_EQ(seen[0][0].word, 0x03u);
    CHECK_EQ(seen[0][1].bits, 16u);
    CHECK_EQ(seen[0][1].word, 0x1234u);
    CHECK_EQ(seen[0][2].bits, 8u);
    CHECK_EQ(seen[1].size(), 1u);
    CHECK_EQ(seen[1][0].bits, 10u);
    CHECK_EQ(b.memory->ends, 2);
    CHECK(!b.memory->selected);

    CHECK_EQ(b.received(0), 0xFCu);
    CHECK_EQ(b.received(1), 0xEDCBu);
    CHECK_EQ(b.received(2), 0x54u);
    CHECK_EQ(b.received(3), 0x000u);
    CHECK(!log.contains("command word bit"));
}

// Bit 30 alone keeps the select to the next entry; bit 31 alone does nothing.
TEST(qspi_command_bit_30_keeps_the_select_and_bit_31_does_nothing) {
    for (const bool keeps : {true, false}) {
        QspiBench b;
        const uint32_t bit = keeps ? 0x4000'0000 : 0x8000'0000;
        for (unsigned i = 0; i < 5; i++) {
            b.entry(i, 0, command(2, 8, false) | (i < 4 ? bit : 0));
        }
        b.start(5);
        CHECK_EQ(b.memory->transactions.size(), keeps ? 1u : 5u);
        CHECK(!b.memory->selected);
    }
}

// Bit 30 on the last entry too: the select stays asserted after the queue, past the reads that see it done, until the
// next queue starts. So does the one that is otherwise held until done is read.
TEST(qspi_select_kept_by_the_last_entry_ends_with_the_next_queue) {
    for (const uint8_t select : {uint8_t(1), uint8_t(2)}) {
        QspiBench b;
        const RecordingChip& chip = select == 1 ? *b.watcher : *b.memory;
        b.entry(0, 0, command(select, 8, true));
        b.entry(1, 0, command(select, 8, true));
        b.start(2);
        b.pass(100'000);
        for (int read = 0; read < 4; read++) {
            b.status();
        }
        CHECK_EQ(b.status() & kDone, kDone);
        CHECK(chip.selected);

        b.write(kStatus, kDone);
        b.entry(0, 0, command(4, 8, false));
        b.start(1);
        CHECK(!chip.selected);
        CHECK_EQ(chip.transactions.size(), 1u);
        CHECK_EQ(chip.transactions[0].size(), 2u);
    }
}

// Another select releases the one before, continue bit or not. With no chip there the line reads high.
TEST(qspi_select_change_releases_the_previous_chip) {
    LogCapture log;
    QspiBench b;
    b.entry(0, 0x0055, command(2, 8, true));
    b.entry(1, 0xAAAA, command(4, 16, true));
    b.entry(2, 0x0001, command(8, 8, false));
    b.entry(3, 0x0001, command(0, 8, false));
    b.start(4);

    CHECK_EQ(b.memory->transactions.size(), 1u);
    CHECK_EQ(b.memory->ends, 1);
    CHECK_EQ(b.latch->transactions.size(), 1u);
    CHECK_EQ(b.latch->ends, 1);
    CHECK_EQ(b.received(1), 0x5555u);
    CHECK_EQ(b.received(2), 0xFFu);
    CHECK_EQ(b.received(3), 0xFFu);
    CHECK_EQ(b.qspi->frames[2], 1u);
    CHECK_EQ(b.qspi->frames[4], 1u);
    CHECK_EQ(b.qspi->frames[8], 1u);
    CHECK(log.contains("chip-select mask 0x08 with no chip attached"));
    CHECK(log.contains("chip-select mask 0x00 with no chip attached"));
}

TEST(qspi_queue_runs_all_32_entries) {
    QspiBench b;
    for (unsigned i = 0; i < 32; i++) {
        b.entry(i, uint16_t(i), command(4, 16, i != 31));
    }
    b.start(32);
    CHECK_EQ(b.latch->transactions.size(), 1u);
    CHECK_EQ(b.latch->transactions[0].size(), 32u);
    CHECK_EQ(b.received(31), 0xFFE0u);
}

// Past entry 31 the queue goes on at 0.
TEST(qspi_queue_wraps_and_the_status_names_the_last_entry) {
    QspiBench b;
    for (unsigned i = 0; i < 32; i++) {
        b.entry(i, uint16_t(i), command(4, 10, false));
        b.write(kReceiveRam + 2 * i, 0xA5A5);
    }
    b.write(kPointers, 0x1E01);
    b.write(kControl, kStart);
    b.pass(1000);
    CHECK_EQ(b.latch->transactions.size(), 4u);
    for (const unsigned i : {30u, 31u, 0u, 1u}) {
        CHECK(b.received(i) != 0xA5A5u);
    }
    CHECK_EQ(b.received(2), 0xA5A5u);
    CHECK_EQ(b.received(29), 0xA5A5u);
    CHECK_EQ(b.status(), 0x8301u);
}

// A chip hears when its select rises: at the end of its last frame, which for the queue's last is when it is done.
TEST(qspi_chip_hears_when_its_select_rises) {
    QspiBench b;
    b.write(kBaud, 5);
    b.pass(1000);
    b.entry(0, 1, command(4, 10, false));
    b.entry(1, 2, command(2, 8, true));
    b.entry(2, 3, command(2, 8, false));
    const uint64_t start = b.m.now();
    b.start(3);
    CHECK(b.latch->rises == std::vector<uint64_t>{start + 3 * 113});
    CHECK_EQ(b.memory->rises.size(), 1u);
    b.pass_to_next_status();
    CHECK_EQ(b.m.now(), b.latch->rises[0]);
    b.pass_to_next_status();
    b.pass_to_next_status();
    CHECK((b.status() & kDone) != 0);
    CHECK(b.m.now() >= b.memory->rises[0]);
    CHECK(b.m.now() < b.memory->rises[0] + 3);  // the first whole clock
}

// The tap sees the chip's reply and its result is cut to the frame; every transaction is told, one without a chip too.
TEST(qspi_tap_and_transactions) {
    QspiBench b;
    std::vector<std::pair<uint8_t, size_t>> told;
    std::vector<uint16_t> out, in;
    b.qspi->on_transaction = [&](uint8_t mask, const std::vector<uint16_t>& tx, const std::vector<uint16_t>& rx) {
        told.emplace_back(mask, tx.size());
        out.insert(out.end(), tx.begin(), tx.end());
        in.insert(in.end(), rx.begin(), rx.end());
    };
    b.qspi->set_tap(2, [&](uint32_t reply, uint64_t now) {
        CHECK_EQ(now, b.m.now());
        return reply ^ 0xFF01;
    });
    b.entry(0, 0x12, command(2, 8, true));
    b.entry(1, 0x34, command(2, 8, false));
    b.entry(2, 0x56, command(4, 8, false));
    b.entry(3, 0x78, command(8, 8, false));
    b.start(4);
    CHECK((told == std::vector<std::pair<uint8_t, size_t>>{{2, 2}, {4, 1}, {8, 1}}));
    CHECK((out == std::vector<uint16_t>{0x12, 0x34, 0x56, 0x78}));
    CHECK((in == std::vector<uint16_t>{0xEC, 0xCA, 0xA9, 0xFF}));
    CHECK_EQ(b.received(0), 0xECu);

    b.qspi->set_tap(2, {});
    b.pass(1000);
    b.status();
    b.write(kStatus, kDone);
    b.start(1);
    CHECK_EQ(b.received(0), 0xEDu);
}

// ---------------------------------------------------------------------- status

// Done comes when the queue's time has passed: 8 clocks, and 17 for 8 bits at divisor 0, which counts as 1. The start
// bit reads 0 at once. A 1 clears a flag in any state and nothing else; a start with done set runs nothing.
TEST(qspi_queue_completion_flag) {
    LogCapture log;
    QspiBench b;
    b.entry(0, 0x0005, command(2, 8, false));
    b.start(1);
    b.pass(24);
    CHECK_EQ(b.status(), 0xE000u);
    CHECK_EQ(b.read(kControl), 0x0200u);
    b.pass(1);
    CHECK_EQ(b.status(), 0x8300u);

    b.start(1);
    CHECK_EQ(b.memory->transactions.size(), 1u);
    CHECK_EQ(b.status(), 0x8300u);
    CHECK(log.contains("error qspi: queue started with the done bit of the last one set"));

    b.write(kStatus, 0);
    CHECK_EQ(b.status(), 0x8300u);
    b.write(kStatus, kDone);
    CHECK_EQ(b.status(), 0x8100u);
    b.write(kControl, 0);
    CHECK_EQ(b.status(), 0x0100u);
    b.write(kStatus, 0xFFFF);
    CHECK_EQ(b.status(), 0x0000u);

    b.start(1);
    CHECK_EQ(b.memory->transactions.size(), 2u);
}

// The state is 0xE while a queue runs, then 8 with bit 9 of the queue control set and the module running, else 0. The
// entry is the last queue's until the first frame ends. Clearing the queue control does not stop a queue.
TEST(qspi_status_follows_the_frames_of_a_queue) {
    QspiBench b;
    for (unsigned i = 0; i < 3; i++) {
        b.entry(i, 0x0005, command(2, 8, i != 2));
    }
    b.start(3);
    for (const uint32_t expected : {0xE000u, 0xE100u, 0xE101u}) {
        CHECK_EQ(b.status(), expected);
        b.pass_to_next_status();
    }
    CHECK_EQ(b.status(), 0x8302u);

    b.write(kStatus, 0x0B00);
    CHECK_EQ(b.status(), 0x8002u);
    b.start(3);
    CHECK_EQ(b.status(), 0xE002u);
    b.write(kControl, 0);
    CHECK_EQ(b.status(), 0xE002u);
    b.pass_to_next_status();
    CHECK_EQ(b.status(), 0xE100u);
    b.write(kStatus, 0x0B00);
    CHECK_EQ(b.status(), 0xE000u);
    b.pass_to_next_status();
    CHECK_EQ(b.status(), 0xE101u);
    b.pass_to_next_status();
    CHECK_EQ(b.status(), 0x0302u);

    b.write(kControl, 0x0200);
    CHECK_EQ(b.status(), 0x8302u);
    b.write(kModuleControl, 0x4000);
    CHECK_EQ(b.status(), 0x0302u);
}

// A running queue takes no start and no pointers, and goes on to its own end.
TEST(qspi_running_queue_ignores_a_start) {
    for (const bool stopped_first : {false, true}) {
        LogCapture log;
        QspiBench b;
        for (unsigned i = 0; i < 3; i++) {
            b.entry(i, 0x0005, command(2, 8, i != 2));
        }
        b.start(3);
        b.pass_to_next_status();
        b.write(kReceiveRam, 0x1234);
        b.write(kPointers, 0x0101);
        CHECK_EQ(b.read(kPointers), 0x0002u);
        if (stopped_first) {
            b.write(kControl, 0);
        }
        b.write(kControl, kStart);
        CHECK(log.contains("error qspi: queue started while one runs"));
        CHECK_EQ(b.status(), 0xE100u);
        b.pass(1000);
        CHECK_EQ(b.status(), 0x8302u);
        CHECK_EQ(b.received(0), 0x1234u);
    }
}

// The select is held until done is read: at the earliest by the second read after the first frame's end.
TEST(qspi_select_held_until_done_is_read) {
    QspiBench b;
    b.entry(0, 0x0100, command(1, 16, true));
    b.entry(1, 0x0200, command(1, 16, false));
    b.start(2);
    CHECK(b.qspi->select_held());
    CHECK(b.watcher->selected);
    CHECK_EQ(b.status() & (kDone | kFrameEnded), 0u);
    b.pass(97);  // past both frames
    CHECK_EQ(b.status() & (kDone | kFrameEnded), uint32_t(kFrameEnded));
    CHECK(b.watcher->selected);
    CHECK_EQ(b.status() & (kDone | kFrameEnded), uint32_t(kDone | kFrameEnded));
    CHECK(!b.watcher->selected);
    CHECK_EQ(b.watcher->ends, 1);
    CHECK(b.watcher->rises.empty());
    CHECK(!b.qspi->select_held());

    // one frame is done and released as any
    b.write(kStatus, kDone);
    b.entry(0, 0x0100, command(1, 16, false));
    b.start(1);
    CHECK(!b.qspi->select_held());
    CHECK_EQ(b.watcher->ends, 2);
}

// A select still held ends with a reset, or with the next queue.
TEST(qspi_held_select_ends_with_a_reset_or_the_next_queue) {
    for (const bool by_reset : {true, false}) {
        QspiBench b;
        b.entry(0, 0x0100, command(1, 16, true));
        b.entry(1, 0x0200, command(1, 16, false));
        b.start(2);
        CHECK(b.watcher->selected);
        if (by_reset) {
            b.m.reset(0);
            CHECK_EQ(b.read(kModuleControl), 0x4000u);
            CHECK_EQ(b.status(), 0u);
            CHECK_EQ(b.read(kTransmitRam), 0u);
        } else {
            b.write(kModuleControl, 0);  // the queue stops, its select does not rise
            CHECK(b.watcher->selected);
            b.write(kModuleControl, kModuleRuns);
            b.entry(0, 0, command(4, 8, false));
            b.start(1);
        }
        CHECK(!b.watcher->selected);
        CHECK_EQ(b.watcher->ends, 1);
        CHECK(!b.qspi->select_held());
    }
}

// Until the time read_stable_until() gives, every read gives the same, and the one at it does not.
TEST(qspi_status_says_until_when_it_reads_the_same) {
    const auto check_until_its_time = [](QspiBench& b) {
        const uint32_t value = b.status();
        const uint64_t until = b.qspi->read_stable_until(0x10, 2);
        CHECK(until > b.m.now());
        CHECK(until != kNever);
        if (until == kNever) {
            return;
        }
        while (b.m.now() < until) {
            CHECK_EQ(b.status(), value);
            b.pass(1);
        }
        CHECK(b.status() != value);
    };

    QspiBench idle;
    idle.status();
    CHECK_EQ(idle.qspi->read_stable_until(0x10, 2), kNever);
    CHECK_EQ(idle.qspi->read_stable_until(0x10, 4), 0u);
    CHECK_EQ(idle.qspi->read_stable_until(0x08, 2), 0u);

    QspiBench two_frames;
    two_frames.entry(0, 0x0005, command(2, 8, true));
    two_frames.entry(1, 0x0006, command(2, 8, false));
    two_frames.start(2);
    check_until_its_time(two_frames);  // the first frame's end
    check_until_its_time(two_frames);  // the queue's
    CHECK_EQ(two_frames.qspi->read_stable_until(0x10, 2), kNever);

    QspiBench held;
    held.entry(0, 0x0100, command(1, 16, true));
    held.entry(1, 0x0200, command(1, 16, false));
    held.start(2);
    check_until_its_time(held);  // from here on each read counts
    CHECK_EQ(held.qspi->read_stable_until(0x10, 2), 0u);
}

// Only the queue control's two bytes start anything: 0x05 to 0x09 is where an access of up to four bytes reaches them.
TEST(qspi_writes_that_reach_the_chips) {
    const Qspi qspi;
    for (const uint32_t offset : {0x00u, 0x04u, 0x0Au, 0x0Cu, 0x10u, 0x400u, 0x480u}) {
        CHECK(!qspi.write_reaches_other_devices(offset));
    }
    for (uint32_t offset = 0x05; offset <= 0x09; offset++) {
        CHECK(qspi.write_reaches_other_devices(offset));
    }
}

// ---------------------------------------------------------------------- registers

TEST(qspi_queue_does_not_run_with_the_module_stopped) {
    LogCapture log;
    QspiBench b;
    b.write(kModuleControl, 0x4000);
    b.entry(0, 0x0005, command(2, 8, false));
    b.start(1);
    b.pass(1000);
    CHECK(b.memory->transactions.empty());
    CHECK_EQ(b.status(), 0u);
    CHECK(log.contains("error qspi: queue started with the module stopped"));

    b.write(kModuleControl, kModuleRuns);
    b.write(kControl, 0);
    b.start(1);
    CHECK_EQ(b.memory->transactions.size(), 1u);
    b.pass(1000);
    CHECK((b.status() & kDone) != 0);
}

// The baud register is locked while a queue runs, and while the module runs with bit 9 of the queue control set. Bit 14
// of the module control reads 1. A module stopped in the middle of a queue never says done.
TEST(qspi_baud_lock_and_the_module_control) {
    QspiBench b;
    CHECK_EQ(b.read(kModuleControl), 0xC000u);
    b.write(kBaud, 5);
    CHECK_EQ(b.read(kBaud), 5u);

    b.entry(0, 0x0005, command(2, 8, false));
    b.start(1);
    b.write(kControl, 0);
    b.write(kBaud, 10);  // the queue runs
    CHECK_EQ(b.read(kBaud), 5u);
    b.pass(1000);
    CHECK((b.status() & kDone) != 0);
    b.write(kControl, 0x0200);
    b.write(kBaud, 10);  // at rest, bit 9 set
    CHECK_EQ(b.read(kBaud), 5u);
    b.write(kControl, 0);
    b.write(kBaud, 10);
    CHECK_EQ(b.read(kBaud), 10u);

    b.write(kStatus, kDone | kFrameEnded);
    b.start(1);
    b.write(kModuleControl, 0);
    CHECK_EQ(b.read(kModuleControl), 0x4000u);
    b.pass(100'000);
    CHECK_EQ(b.status() & kDone, 0u);
}

// What the registers keep of 0xFFFF. The second queue's status keeps nothing.
TEST(qspi_registers_keep_their_bits) {
    QspiBench b;
    for (const auto& [offset, kept] : {std::pair{0x04u, 0x7Fu}, std::pair{0x06u, 0x1FFu}, std::pair{0x0Cu, 0x1F1Fu},
                                       std::pair{0x0Eu, 0x1F1Fu}, std::pair{0x12u, 0u}}) {
        b.write(map::kQspi + offset, 0xFFFF);
        CHECK_EQ(b.read(map::kQspi + offset), kept);
    }
    b.entry(0, 0, command(4, 10, false));
    b.entry(1, 1, command(4, 10, false));
    b.write(kPointers, 0x0001);
    b.write(kControl, kStart);
    b.pass(1000);
    CHECK_EQ(b.m.mem.read(kStatus, 4), 0x8301'0000u);
}

// +0x14 := 0x80 is stored quietly; any other value, or a read, is a use that is not understood.
TEST(qspi_register_14_warns_only_on_an_unknown_value) {
    LogCapture log;
    QspiBench b;
    b.write(map::kQspi + 0x14, 0x80);
    CHECK(!log.contains("+0x14"));
    b.write(map::kQspi + 0x14, 0x40);
    CHECK(log.contains("write 0x40 (2 bytes) to register +0x14"));
    CHECK(!log.contains("read (2 bytes) of register +0x14"));
    CHECK_EQ(b.read(map::kQspi + 0x14), 0x40u);
    CHECK(log.contains("read (2 bytes) of register +0x14"));
}

TEST(qspi_registers_that_warn_only_on_a_non_zero_write) {
    LogCapture log;
    QspiBench b;
    for (const uint32_t offset : {0x0Au, 0x1Cu, 0x1Eu}) {
        b.write(map::kQspi + offset, 0);
    }
    CHECK(!log.contains("model gap"));
    b.write(map::kQspi + 0x1E, 0x12);
    CHECK(log.contains("write 0x12 (2 bytes) to register +0x1E"));
    CHECK(!log.contains("+0x1C"));
}

// Bytes of the status clear their own flags; a word there clears with its high half and is reported, as is an access
// past the registers.
TEST(qspi_accesses_wider_than_a_register) {
    QspiBench b;
    b.entry(0, 0x0005, command(2, 8, false));
    b.start(1);
    b.pass(1000);
    CHECK_EQ(b.status(), 0x8300u);
    b.m.mem.write(kStatus + 1, 1, 0xFF);
    CHECK_EQ(b.status(), 0x8300u);
    b.m.mem.write(kStatus, 1, 0x01);
    CHECK_EQ(b.status(), 0x8200u);
    CHECK_EQ(b.m.mem.bad_accesses.count(), 0u);

    b.m.mem.write(kStatus, 4, 0x0000'0200);
    CHECK_EQ(b.status(), 0x8200u);
    CHECK_EQ(b.m.mem.bad_accesses.count(BadAccessKind::WiderThanRegister), 1u);
    CHECK_EQ(b.m.mem.bad_accesses.first().at(0).address, kStatus);
    CHECK(b.m.mem.bad_accesses.first().at(0).write);
    b.m.mem.write(kStatus, 4, 0x0200'0000);
    CHECK_EQ(b.status(), 0x8000u);

    b.write(map::kQspi + 0x500, 1);
    CHECK_EQ(b.m.mem.bad_accesses.count(BadAccessKind::BeyondRegisters), 1u);
    CHECK_EQ(b.read(map::kQspi + 0x500), 0u);
    CHECK_EQ(b.m.mem.bad_accesses.count(BadAccessKind::PastBlock), 1u);
}

// ---------------------------------------------------------------------- time

// 8 clocks a queue, bits + 0.5 bit times of 2^(prescaler + 1) x divisor a frame, 10/3 between frames.
TEST(qspi_transfer_time_follows_the_divisor_and_the_prescaler) {
    struct Case {
        unsigned frames;
        unsigned bits;
        uint32_t prescaler;
        uint64_t clocks;
    };
    for (const Case& c : {Case{2, 10, 0, 222}, Case{5, 8, 2, 1722}, Case{2, 10, 3, 1692}, Case{1, 10, 0, 113},
                          Case{10, 10, 0, 1088}, Case{8, 16, 0, 1352}}) {
        QspiBench b;
        b.write(kBaud, 5);
        for (unsigned i = 0; i < c.frames; i++) {
            b.entry(i, uint16_t(i), command(4, c.bits, i + 1 < c.frames) | (c.prescaler << 24));
        }
        b.start(c.frames);
        CHECK_EQ(b.latch->transactions.size(), 1u);  // at once
        b.pass(c.clocks - 1);
        CHECK_EQ(b.status() & kDone, 0u);
        b.pass(1);
        CHECK((b.status() & kDone) != 0);
    }
}

// Command bit 28 puts 4 x DSCKL clocks (0: 128) in place of the half bit, bit 29 adds 32 x DTL (0: 512) less 5.
// Without the bits the registers change nothing.
TEST(qspi_delay_registers_lengthen_a_frame_only_with_their_command_bits) {
    struct Case {
        uint16_t sck_delay;
        uint16_t transfer_delay;
        uint32_t command_bits;
        uint64_t clocks;
    };
    for (const Case& c : {Case{0x7F, 0x1FF, 0, 222}, Case{0x7F, 1, 0x1000'0000, 1228}, Case{0, 1, 0x1000'0000, 1236},
                          Case{1, 4, 0x2000'0000, 468}, Case{1, 0, 0x2000'0000, 32980}}) {
        QspiBench b;
        b.write(kBaud, 5);
        b.write(map::kQspi + 0x04, c.sck_delay);
        b.write(map::kQspi + 0x06, c.transfer_delay);
        for (unsigned i = 0; i < 2; i++) {
            b.entry(i, uint16_t(i), command(4, 10, i == 0) | c.command_bits);
        }
        b.start(2);
        b.pass(c.clocks - 1);
        CHECK_EQ(b.status() & kDone, 0u);
        b.pass(1);
        CHECK((b.status() & kDone) != 0);
    }
}

// The clocks are the system's: at half the rate a queue takes twice as long.
TEST(qspi_transfer_time_follows_the_core_clock) {
    QspiBench b;
    b.m.set_core_clock(40'000'000);
    const uint64_t ticks = b.m.ticks_per_core_cycle();
    CHECK_EQ(ticks, 6u);
    b.entry(0, 0, command(4, 8, false));
    const uint64_t start = b.m.now();
    b.start(1);
    CHECK_EQ(b.latch->rises.at(0), start + 25 * ticks);
}

// ---------------------------------------------------------------------- snapshots

// A queue with its select held goes on from a snapshot as it did, and the chips are in it.
TEST(qspi_snapshot_in_the_middle_of_a_queue) {
    QspiBench b;
    b.entry(0, 0x0100, command(1, 16, true));
    b.entry(1, 0x0200, command(1, 16, false));
    b.start(2);
    b.pass(50);
    CHECK((b.status() & kFrameEnded) != 0);
    b.latch->saved = 7;
    std::vector<uint8_t> snapshot;
    b.qspi->save(snapshot);

    b.latch->saved = 9;
    b.pass(50);
    const uint32_t done = b.status();
    CHECK((done & kDone) != 0);
    CHECK(!b.qspi->select_held());
    std::vector<uint8_t> later;
    b.qspi->save(later);
    CHECK(snapshot != later);

    const uint8_t* in = snapshot.data();
    b.qspi->load(in);
    CHECK_EQ(in - snapshot.data(), ptrdiff_t(snapshot.size()));
    CHECK_EQ(b.latch->saved, 7);
    CHECK(b.qspi->select_held());
    std::vector<uint8_t> again;
    b.qspi->save(again);
    CHECK(snapshot == again);
    b.watcher->selected = true;
    CHECK_EQ(b.status(), done);
}
