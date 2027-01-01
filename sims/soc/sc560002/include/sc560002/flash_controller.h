// The flash controller at 0xF60000 and the programming and erasing of the array at address 0.
//
// It is the H7Fa flash module of the MPC5553 and MPC5554 (RM chapter 13), and not the CMFR of the MMC2107, whose
// registers are others. Bits are numbered from the lowest here; the manual numbers them from the highest.
//
//   +0x00 MCR     SIZE 27:24 = 5 (1.5 MiB), LAS 22:20 = 3 (sixteen low blocks of 16 KiB), MAS 16 = 0 (two mid blocks
//                 of 128 KiB), 13:12 read 1. EER 15 and RWE 14: 1 clears. PEAS 11 reads 0. DONE 10 and PEG 9 are read
//                 only. STOP 6, PGM 4, PSUS 3, ERS 2, ESUS 1, EHV 0.
//   +0x04 LMLR    locks of the low and mid blocks; the password 0xA1A11111 sets bit 31, which lets them be written
//   +0x08 HLR     locks of the high blocks, 0xB2B22222
//   +0x0C SLMLR   a second set of low and mid locks, 0xC3C33333. A block is locked if either locks it.
//   +0x10 LMSR    the low and mid blocks to erase
//   +0x14 HSR     the high ones
//   +0x18 AR      where an operation failed, read only
//   +0x1C BIUCR, +0x20 BIUAPR   the bus interface, stored: there are no read buffers here
//
// To program, set PGM, store the words of a page of 32 bytes (the first store fixes which) and set EHV; to erase, set
// ERS, select blocks, store anywhere in the array and set EHV. DONE reads 0 until the operation ends, which is when
// the bytes change. They change in the machine's flash, where resets leave them.
//
// An operation on a locked block changes nothing, takes no time and sets PEG like one that worked (measured): only
// reading back tells. Here it is also logged, as is all that the manual does not allow or does not settle.
//
// There is no shadow row. Its place in the MPC5554, 0xFFFC00 on, is a transfer error (measured). SLOCK and SSLOCK, bit
// 20 of LMLR and SLMLR, are stored and lock nothing.
//
// Each doubleword has 8 check bits, which are cells too: programming can only clear them. One programmed a second time
// holds the AND of both values and the AND of their check bits, which often do not fit each other any more. ecc_read()
// decodes it as the chip does. That is for the test words (test_words.h); reads elsewhere give the array's bytes.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "mcore/device.h"
#include "mcore/memory_map.h"
#include "sc560002/map.h"

namespace sim::sc560002 {

class FlashController final : public mcore::Device, public mcore::FlashWritePort {
   public:
    static constexpr std::array<mcore::DeviceRegister, 9> kRegisters{{
        {"MCR", 0x00, 4},
        {"LMLR", 0x04, 4},
        {"HLR", 0x08, 4},
        {"SLMLR", 0x0C, 4},
        {"LMSR", 0x10, 4},
        {"HSR", 0x14, 4},
        {"AR", 0x18, 4},
        {"BIUCR", 0x1C, 4},
        {"BIUAPR", 0x20, 4},
    }};

    static constexpr uint32_t kArraySize = map::kFlashSize;

    // From EHV to DONE, measured. A program has up to four pulses for each doubleword, see program_pulses().
    static constexpr double kProgramBaseSeconds = 4.28e-6;
    static constexpr double kProgramPulseSeconds = 0.97e-6;
    static constexpr double kHighBlockProgramSeconds = 1.0e-6;  // more, in a high block
    static constexpr double kNothingToProgramSeconds = 0.9e-6;
    // One that asks a programmed cell to be 1 tries until it gives up: 1.69 to 2.31 ms.
    static constexpr double kFailedProgramSeconds = 1.69e-3;
    static constexpr double kSmallBlockEraseSeconds = 0.162;  // 16 KiB
    static constexpr double kLargeBlockEraseSeconds = 0.236;  // 128 KiB
    static constexpr unsigned kDoublewordPulses = 4;

    static constexpr double program_seconds(unsigned pulses, bool high_block) {
        if (pulses == 0) {
            return kNothingToProgramSeconds;
        }
        return kProgramBaseSeconds + kProgramPulseSeconds * double(pulses) +
               (high_block ? kHighBlockProgramSeconds : 0);
    }

    // The check bits of a doubleword. All ones for an erased one.
    static uint8_t check_bits(uint64_t value);
    // The pulses that program `value` over `old`: the 72 cells are programmed in four groups of 18, and a group with
    // none to clear is left out. `old_check` is for a doubleword whose check bits are not check_bits(old).
    static unsigned program_pulses(uint64_t old, uint64_t value);
    static unsigned program_pulses(uint64_t old, uint8_t old_check, uint64_t value);

    static mcore::Placement placement() {
        return {.base = map::kFlashController, .size = map::kPage};
    }

    FlashController();

    enum class EccRead : uint8_t { Clean, Corrected, Uncorrectable };
    // Decodes the doubleword that has the array's byte `offset`. `value` is what a read gives.
    EccRead ecc_read(uint32_t offset, uint64_t& value) const;

    // The doublewords whose check bits do not fit their data, by offset, with those check bits. For who keeps the
    // array's bytes over a power cycle.
    size_t stale_doublewords() const {
        return stale_check_.size();
    }
    std::vector<std::pair<uint32_t, uint8_t>> stale_checks() const {
        return {stale_check_.begin(), stale_check_.end()};
    }
    void set_stale_checks(const std::vector<std::pair<uint32_t, uint8_t>>& checks) {
        stale_check_ = {checks.begin(), checks.end()};
    }

    // For each block that an erase has cleared.
    std::function<void(uint32_t base, uint32_t size)> on_erased;
    // A read of the flash had an error: sets EER.
    void ecc_event();

    struct Counts {
        uint64_t programs = 0;  // all that completed, whether they verified or not
        uint64_t erases = 0;
        uint64_t blocks_erased = 0;
        uint64_t locked = 0;         // operations on locked blocks
        uint64_t failures = 0;       // operations that left PEG clear
        uint64_t problems = 0;       // what was logged, or would have been
        double program_seconds = 0;  // of those that left PEG set
        double erase_seconds = 0;
    };
    const Counts& counts() const {
        return counts_;
    }
    uint32_t mcr() const;
    // Whether the array has been programmed or erased since it was built.
    bool array_changed() const {
        return array_changed_;
    }

    // The array takes stores while PGM or ERS is set.
    bool takes_writes() const override;
    void array_write(uint32_t address, unsigned size, uint32_t value) override;

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;
    std::span<const mcore::DeviceRegister> registers() const override {
        return kRegisters;
    }

   private:
    enum class Space : uint8_t { Low, Mid, High };
    struct Block {
        Space space;
        unsigned index;
        uint32_t base;
        uint32_t size;
    };
    enum class Operation : uint8_t { None, Program, Erase };

    static constexpr uint32_t kPageBytes = 32;
    static constexpr uint32_t kDoublewordBytes = 8;
    static constexpr unsigned kPageWords = kPageBytes / 4;
    static constexpr unsigned kPageDoublewords = kPageBytes / kDoublewordBytes;

    static std::optional<Block> block_at(uint32_t address);
    // Those that the bits of LMSR and HSR name, lowest first: the order of an erase.
    static std::vector<Block> blocks_of(uint32_t low_mid_bits, uint32_t high_bits);
    bool locked(const Block& block) const;

    uint32_t* register_at(uint32_t offset);
    void write_register(uint32_t offset, uint32_t value);
    void write_lock(uint32_t& lock, uint32_t value, uint32_t password, uint32_t writable, uint32_t always_locked);
    void write_select(uint32_t& select, uint32_t value);

    void write_mcr(uint32_t value, uint32_t ones_written);
    void change_stop(bool set);
    void change_erase(bool set);
    void change_program(bool set);
    void change_high_voltage(bool set);

    void program_write(uint32_t address, unsigned size, uint32_t value);
    void start_operation();
    void finish_operation();
    void abort_operation(const std::string& why);
    double erase_duration() const;
    double program_duration() const;
    void complete_program();
    void complete_erase();
    uint64_t ticks(double seconds) const;

    // A doubleword of the page being programmed: where it is, what it holds and what was stored there.
    struct Write {
        uint32_t offset;
        uint64_t old;
        uint8_t old_check;
        uint64_t value;  // ones where nothing was stored

        bool fails() const;  // it asks a programmed cell to be 1
    };
    std::vector<Write> page_writes() const;  // those with a word stored

    std::span<const uint8_t> array() const;
    uint64_t array_doubleword(uint32_t offset) const;
    uint8_t stored_check(uint32_t offset, uint64_t data) const;
    void store(uint32_t address, const std::vector<uint8_t>& bytes);
    void keep_original();

    // Logs what software should not do, the first few times.
    void problem(const std::string& what);

    uint32_t status_ = 0;  // MCR without the configuration
    uint32_t low_mid_lock_ = 0;
    uint32_t high_lock_ = 0;
    uint32_t secondary_lock_ = 0;
    uint32_t low_mid_select_ = 0;
    uint32_t high_select_ = 0;
    uint32_t failed_address_ = 0;
    uint32_t bus_control_ = 0;
    uint32_t bus_protection_ = 0;

    bool interlocked_ = false;  // the first store of the sequence has been made
    uint32_t page_address_ = 0;
    std::array<uint32_t, kPageWords> page_words_{};
    uint8_t page_words_written_ = 0;  // a bit for each
    Operation running_ = Operation::None;
    uint64_t done_at_ = 0;
    double running_seconds_ = 0;

    std::map<uint32_t, uint8_t> stale_check_;
    bool array_changed_ = false;
    std::vector<uint8_t> original_;  // the array as built, from its first change on, for an older snapshot
    Counts counts_;
};

}  // namespace sim::sc560002
