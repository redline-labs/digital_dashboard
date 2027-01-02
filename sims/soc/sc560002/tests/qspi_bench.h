// A queued SPI with chips that write down what they see, as a program reaches it.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "sc560002/map.h"
#include "sc560002/qspi.h"
#include "serial_bench.h"

namespace sim::sc560002::test {

inline constexpr uint32_t kModuleControl = map::kQspi + 0x00;
inline constexpr uint32_t kBaud = map::kQspi + 0x02;
inline constexpr uint32_t kControl = map::kQspi + 0x08;
inline constexpr uint32_t kPointers = map::kQspi + 0x0C;
inline constexpr uint32_t kStatus = map::kQspi + 0x10;
inline constexpr uint32_t kTransmitRam = map::kQspi + 0x400;
inline constexpr uint32_t kReceiveRam = map::kQspi + 0x440;
inline constexpr uint32_t kCommandRam = map::kQspi + 0x480;

inline constexpr uint16_t kModuleRuns = 0xC000;
inline constexpr uint16_t kStart = 0x8200;  // with bit 9, as programs write it
inline constexpr uint16_t kDone = 0x0200;
inline constexpr uint16_t kFrameEnded = 0x0100;

// A command: the select mask, which the word has inverted, the frame's bits (16 is 0 in it) and the continue bit.
inline uint32_t command(uint8_t select, unsigned bits, bool keep_select) {
    return (keep_select ? 0x4000'0000u : 0u) | ((bits & 0xF) << 16) | uint8_t(~select);
}

// Answers each frame with the complement of the word, and keeps every transaction.
struct RecordingChip final : SpiSlave {
    struct Frame {
        uint32_t word;
        unsigned bits;
    };
    std::vector<std::vector<Frame>> transactions;
    std::vector<uint64_t> rises;
    bool selected = false;
    int ends = 0;
    uint8_t saved = 0;  // in a snapshot

    const char* name() const override {
        return "recorder";
    }
    void begin() override {
        CHECK(!selected);
        selected = true;
        transactions.emplace_back();
    }
    uint32_t xfer(uint32_t word, unsigned bits) override {
        CHECK(selected);
        transactions.back().push_back({word, bits});
        return ~word;
    }
    void select_rises_at(uint64_t time) override {
        CHECK(selected);
        rises.push_back(time);
    }
    void end() override {
        CHECK(selected);
        selected = false;
        ends++;
    }
    void save(std::vector<uint8_t>& out) const override {
        out.push_back(saved);
    }
    void load(const uint8_t*& in) override {
        saved = *in++;
    }
};

struct QspiBench : BareMachine {
    std::shared_ptr<Qspi> qspi = std::make_shared<Qspi>();
    std::shared_ptr<RecordingChip> memory = std::make_shared<RecordingChip>();   // on select mask 2
    std::shared_ptr<RecordingChip> latch = std::make_shared<RecordingChip>();    // 4
    std::shared_ptr<RecordingChip> watcher = std::make_shared<RecordingChip>();  // 1, held until done is read

    QspiBench() {
        qspi->attach(2, memory);
        qspi->attach(4, latch);
        qspi->attach(1, watcher, Qspi::SelectRelease::WhenDoneIsRead);
        m.add(qspi, Qspi::placement(map::kQspi));
        write(kModuleControl, kModuleRuns);
    }

    uint32_t read(uint32_t address) {
        return m.mem.read(address, 2);
    }
    void write(uint32_t address, uint16_t value) {
        m.mem.write(address, 2, value);
    }
    uint32_t status() {
        return read(kStatus);
    }
    void entry(unsigned i, uint16_t word, uint32_t command_word) {
        write(kTransmitRam + 2 * i, word);
        m.mem.write(kCommandRam + 4 * i, 4, command_word);
    }
    // entries 0 to count - 1
    void start(unsigned count) {
        write(kPointers, uint16_t(count - 1));
        write(kControl, kStart);
    }
    uint32_t received(unsigned i) {
        return read(kReceiveRam + 2 * i);
    }
    // the clocks until the status first reads otherwise
    uint64_t pass_to_next_status() {
        const uint32_t before = status();
        uint64_t clocks = 0;
        while (clocks < 100'000 && status() == before) {
            pass(1);
            clocks++;
        }
        return clocks;
    }
};

}  // namespace sim::sc560002::test
