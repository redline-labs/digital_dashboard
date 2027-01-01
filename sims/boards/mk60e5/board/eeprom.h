// The serial EEPROM on SPI select mask 2: an ST M95160-W, 2 KiB in pages of 32 bytes, in frames of 8 bits.
//
// As its data sheets describe it, where the unit was measured as measured (docs/sims/mk60e5-power.md):
//
//   Addresses    16 bits, of which 15:11 mean nothing: the array repeats every 2 KiB. A READ runs on through all of it
//                and wraps, a WRITE rolls over within its page.
//   The select   every instruction that changes something is executed at its rise, and only if it rises right at the
//                end: WREN and WRDI after their 8 bits, WRSR after one data byte, WRITE at a byte boundary after one or
//                more.
//   WEL          set by WREN; cleared by WRDI, at the end of a WRITE's or a WRSR's cycle and at power-up. Without it
//                neither is executed. One that the protection refuses leaves it set (measured for a WRITE).
//   The cycle    a WRITE or a WRSR takes the write time from the select's rise. Until then only RDSR is answered, and
//                the cells hold what they held.
//   Power lost   during a cycle: it erases the bytes in its first half and programs them in its second, one after the
//   in a cycle   other as they came. Those not reached keep the old value or stay erased. A status write is lost. That
//                is an assumption.
//
// sims/devices/spi_eeprom is another family of the series (one address byte, no write time): see the docs.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "common/clock.h"
#include "common/common.h"
#include "sc560002/spi_chip.h"

namespace sim::mk60e5 {

class Eeprom : public sc560002::SpiSlave {
   public:
    // The first byte of every select.
    enum class Command : uint8_t {
        Wrsr = 0x01,
        Write = 0x02,
        Read = 0x03,
        Wrdi = 0x04,
        Rdsr = 0x05,
        Wren = 0x06,
    };

    // The status register. Bits 6:4 read 0.
    static constexpr uint8_t kStatusWip = 0x01;  // a write cycle in progress
    static constexpr uint8_t kStatusWel = 0x02;  // write enable latch
    static constexpr uint8_t kStatusBp0 = 0x04;  // block protect, BP1:BP0: nothing, the upper quarter, half, all
    static constexpr uint8_t kStatusBp1 = 0x08;
    static constexpr uint8_t kStatusSrwd = 0x80;  // with the /W pin low the register cannot be written
    static constexpr uint8_t kStatusNonVolatileMask = kStatusBp0 | kStatusBp1 | kStatusSrwd;

    static constexpr uint32_t kSizeBytes = 0x800;
    static constexpr uint32_t kPageBytes = 32;

    Eeprom() : cells_(kSizeBytes, 0xFF) {
    }

    const char* name() const override {
        return "eeprom";
    }
    void begin() override;
    uint32_t xfer(uint32_t word, unsigned bits) override;
    void select_rises_at(uint64_t time) override {
        select_rise_ = time;
    }
    void end() override;

    // The cells. A cycle that has ended shows in them after settle().
    const std::vector<uint8_t>& cells() const {
        return cells_;
    }
    void set_cell(uint32_t address, uint8_t value) {
        cells_[address] = value;
    }
    // The leading cells, from an image; what it has beyond the array is ignored.
    void set_cells(std::span<const uint8_t> image);
    void settle(uint64_t t);

    // Without a clock a write cycle ends at once.
    void connect_clock(common::Clock clock) {
        clock_ = std::move(clock);
    }
    void set_write_cycle_s(double seconds) {
        write_cycle_s_ = seconds;
    }
    void set_wp_pin(bool level) {
        wp_pin_ = level;
    }
    // A fault: from this time (seconds) on a write cycle does not end. Negative: never.
    void set_stuck_from(double seconds) {
        stuck_from_ = seconds;
    }

    // Every write cycle that starts, with the address of the first byte written, none for the status register.
    std::function<void(uint64_t start, uint64_t end, std::optional<uint32_t> address)> on_cycle;
    // Every WREN, WRDI, WRITE and WRSR, when the select has risen and before it is executed: the address (WRITE, else
    // 0), the data bytes, and what becomes of it: "ok", "busy" (a cycle in progress), "nowel", "protect", "nodata",
    // "framing" (the select rose at the wrong place).
    std::function<void(uint8_t op, uint32_t address, const uint8_t* data, int n, const char* outcome)> on_command;

    // The non-volatile bits of the status register.
    uint8_t status_nv() const {
        return status_nv_;
    }
    void set_status_nv(uint8_t bits) {
        status_nv_ = bits;
    }
    bool busy(uint64_t t) const {
        return cycle_.active && (t < cycle_.end || cycle_.stuck);
    }
    // As RDSR returns it at `t`.
    uint8_t status(uint64_t t);
    // The first protected address, kSizeBytes if none is.
    uint32_t protected_from() const;

    void power_fail(uint64_t t);
    void power_up();
    void on_power(bool good, uint64_t now) {
        good ? power_up() : power_fail(now);
    }

    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

    struct Counts {
        uint64_t writes = 0;  // bytes, a page's each once
        uint64_t cycles = 0;
        uint64_t ignored_busy = 0;
        uint64_t refused_protect = 0;
        uint64_t refused_wel = 0;
        uint64_t cut = 0;  // cycles that the supply's loss ended
        uint64_t wrsr = 0;
    };
    const Counts& counts() const {
        return counts_;
    }
    // Bytes read.
    uint64_t reads() const {
        return reads_;
    }

   private:
    enum class Outcome : uint8_t { Ok, Busy, NoWel, Protected, NoData, Framing };
    static const char* name_of(Outcome outcome);

    struct Cycle {
        bool active = false;
        bool stuck = false;
        bool status_write = false;
        uint8_t status = 0;  // what a status write stores
        uint32_t address = 0;
        uint64_t start = 0;
        uint64_t end = 0;
        uint64_t count = 0;                       // bytes to write, a page's at most
        std::array<uint8_t, kPageBytes> bytes{};  // in the order they came

        // Where the byte number `k` goes: the address rolls over within the page.
        uint32_t address_of(uint64_t k) const {
            constexpr uint32_t kOffsetMask = kPageBytes - 1;
            return (address & ~kOffsetMask) | ((address + uint32_t(k)) & kOffsetMask);
        }
    };
    // The instruction being clocked in. The master exchanges all frames of a select at once, so a snapshot never falls
    // into one.
    struct Instruction {
        Command command{};
        bool ignored = false;  // a cycle was in progress
        int frames = 0;
        unsigned bits = 0;
        uint32_t address = 0;
        std::vector<uint8_t> data;
    };

    bool is_stuck_now() const;
    bool status_register_locked() const {
        return (status_nv_ & kStatusSrwd) != 0 && !wp_pin_;
    }
    void start_instruction(uint8_t opcode);
    uint32_t read_next();
    bool select_rose_at_the_end() const;
    Outcome outcome() const;
    Cycle cycle_of_instruction() const;
    void start_cycle();
    void cut_write(double progress);

    std::vector<uint8_t> cells_;
    uint8_t status_nv_ = 0;
    bool write_enable_latch_ = false;
    bool wp_pin_ = true;
    Cycle cycle_;
    Counts counts_;
    uint64_t reads_ = 0;

    common::Clock clock_;
    double write_cycle_s_ = 0.005;  // the data sheet's maximum
    double stuck_from_ = -1;

    Instruction instruction_;
    uint64_t select_rise_ = 0;
};

}  // namespace sim::mk60e5
