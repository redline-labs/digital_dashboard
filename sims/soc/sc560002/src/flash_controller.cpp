// The registers. What the operations do to the array is in flash_array.cpp.
#include "sc560002/flash_controller.h"

#include <array>

#include <spdlog/spdlog.h>

#include "common/model_gap.h"
#include "mcore/machine.h"
#include "sc560002/lanes.h"

namespace sim::sc560002 {

namespace {

constexpr uint32_t kMcr = 0x00;
constexpr uint32_t kLmlr = 0x04;
constexpr uint32_t kHlr = 0x08;
constexpr uint32_t kSlmlr = 0x0C;
constexpr uint32_t kLmsr = 0x10;
constexpr uint32_t kHsr = 0x14;
constexpr uint32_t kAr = 0x18;
constexpr uint32_t kBiucr = 0x1C;
constexpr uint32_t kBiuapr = 0x20;
constexpr uint32_t kRegistersEnd = 0x24;
constexpr unsigned kWidth = 4;

// MCR
constexpr uint32_t kEhv = 1u << 0;
constexpr uint32_t kEsus = 1u << 1;
constexpr uint32_t kErs = 1u << 2;
constexpr uint32_t kPsus = 1u << 3;
constexpr uint32_t kPgm = 1u << 4;
constexpr uint32_t kStop = 1u << 6;
constexpr uint32_t kPeg = 1u << 9;
constexpr uint32_t kDone = 1u << 10;
constexpr uint32_t kRwe = 1u << 14;
constexpr uint32_t kEer = 1u << 15;
// SIZE 5, LAS 3, MAS 0. (The manual lists SIZE 5 for the MPC5553, whose LAS is 6.)
constexpr uint32_t kConfiguration = 5u << 24 | 3u << 20 | 3u << 12;
// Of the control bits that a write changes only the first in this order is changed (RM table 13-7).
constexpr std::array<uint32_t, 5> kControlPriority = {kStop, kErs, kPgm, kEhv, kEsus | kPsus};

// The locks and the selections. MLOCK 2 and 3 and the high locks from 8 on are of blocks that do not exist.
constexpr uint32_t kLockEnable = 1u << 31;
constexpr uint32_t kLowMidPassword = 0xA1A11111;
constexpr uint32_t kHighPassword = 0xB2B22222;
constexpr uint32_t kSecondaryPassword = 0xC3C33333;
constexpr uint32_t kShadowLock = 1u << 20;
constexpr uint32_t kLowMidBlocks = 0x3FFFF;
constexpr uint32_t kLowMidWritable = kShadowLock | kLowMidBlocks;
constexpr uint32_t kLowMidAbsent = 0xCu << 16;
constexpr uint32_t kHighBlocks = 0xFF;
constexpr uint32_t kHighAbsent = 0x0FFFFF00;

constexpr uint32_t kBusControlAfterReset = 0x0000FF00;  // APC, WWSC, RWSC
constexpr uint32_t kBusProtectionWritable = 0x3FF;      // M4AP to M0AP; the rest reads 1

constexpr uint64_t kLoggedProblems = 20;

model_gap::Once<1> stop_mode;
model_gap::Once<1> suspend;

}  // namespace

FlashController::FlashController() : Device("flash", common::Timing::Timed) {
    reset();
}

void FlashController::reset() {
    if (running_ != Operation::None) {
        abort_operation("a reset during the high-voltage operation");
    }
    status_ = kDone | kPeg;
    // All locked. (The MPC5554 takes these from its shadow row; taken as one that is erased.)
    low_mid_lock_ = kLowMidWritable | kLowMidAbsent;
    secondary_lock_ = kLowMidWritable | kLowMidAbsent;
    high_lock_ = kHighBlocks | kHighAbsent;
    low_mid_select_ = 0;
    high_select_ = 0;
    failed_address_ = 0;
    bus_control_ = kBusControlAfterReset;
    bus_protection_ = ~0u;
    interlocked_ = false;
    page_words_written_ = 0;
}

uint32_t FlashController::mcr() const {
    return kConfiguration | status_;
}

void FlashController::ecc_event() {
    status_ |= kEer;
}

void FlashController::problem(const std::string& what) {
    counts_.problems++;
    if (counts_.problems <= kLoggedProblems) {
        SPDLOG_ERROR("flash: {} at {:.6f} s{}", what, machine_ != nullptr ? machine_->seconds() : 0.0,
                     counts_.problems == kLoggedProblems ? "; further flash errors are only counted" : "");
    }
}

// ---------------------------------------------------------------------- the register file

// Those that are kept as they read: all but MCR.
uint32_t* FlashController::register_at(uint32_t offset) {
    switch (offset) {
        case kLmlr: return &low_mid_lock_;
        case kHlr: return &high_lock_;
        case kSlmlr: return &secondary_lock_;
        case kLmsr: return &low_mid_select_;
        case kHsr: return &high_select_;
        case kAr: return &failed_address_;
        case kBiucr: return &bus_control_;
        case kBiuapr: return &bus_protection_;
        default: return nullptr;
    }
}

uint32_t FlashController::read(uint32_t offset, unsigned size) {
    if (offset + size > kRegistersEnd) {
        mcore::bus_note::beyond_registers();
    }
    const uint32_t lane = offset % kWidth;
    if (offset - lane == kMcr) {
        return lane_read(mcr(), kWidth, lane, size);
    }
    const uint32_t* const reg = register_at(offset - lane);
    return reg != nullptr ? lane_read(*reg, kWidth, lane, size) : 0;
}

void FlashController::write(uint32_t offset, unsigned size, uint32_t value) {
    if (offset + size > kRegistersEnd) {
        mcore::bus_note::beyond_registers();
    }
    const uint32_t lane = offset % kWidth;
    if (offset - lane == kMcr) {
        write_mcr(lane_write(mcr(), kWidth, lane, size, value), lane_ones(kWidth, lane, size, value));
        return;
    }
    if (const uint32_t* const reg = register_at(offset - lane)) {
        write_register(offset - lane, lane_write(*reg, kWidth, lane, size, value));
    }
}

void FlashController::write_register(uint32_t offset, uint32_t value) {
    switch (offset) {
        case kLmlr: return write_lock(low_mid_lock_, value, kLowMidPassword, kLowMidWritable, kLowMidAbsent);
        case kHlr: return write_lock(high_lock_, value, kHighPassword, kHighBlocks, kHighAbsent);
        case kSlmlr: return write_lock(secondary_lock_, value, kSecondaryPassword, kLowMidWritable, kLowMidAbsent);
        case kLmsr: return write_select(low_mid_select_, value & kLowMidBlocks);
        case kHsr: return write_select(high_select_, value & kHighBlocks);
        case kBiucr: bus_control_ = value; return;
        case kBiuapr: bus_protection_ = value | ~kBusProtectionWritable; return;
        default: return;  // AR
    }
}

void FlashController::write_lock(uint32_t& lock, uint32_t value, uint32_t password, uint32_t writable,
                                 uint32_t always_locked) {
    if (value == password) {
        lock |= kLockEnable;
    } else if ((lock & kLockEnable) != 0) {
        lock = kLockEnable | (value & writable) | always_locked;
    }
}

void FlashController::write_select(uint32_t& select, uint32_t value) {
    if ((status_ & kErs) != 0 && interlocked_) {
        problem("block select written after the erase's interlock write: ignored (manual: not writable then)");
        return;
    }
    select = value;
}

// ---------------------------------------------------------------------- MCR

// `value` is the register with the written bytes in it, and `ones_written` the ones among those.
void FlashController::write_mcr(uint32_t value, uint32_t ones_written) {
    status_ &= ~(ones_written & (kEer | kRwe));
    const uint32_t changed = value ^ mcr();
    for (const uint32_t control : kControlPriority) {
        const uint32_t bits = changed & control;
        if (bits == 0) {
            continue;
        }
        const bool set = (value & bits) != 0;
        switch (control) {
            case kStop: change_stop(set); break;
            case kErs: change_erase(set); break;
            case kPgm: change_program(set); break;
            case kEhv: change_high_voltage(set); break;
            default:
                if (set) {
                    model_gap::warn(suspend, "flash: the suspend of an operation (MCR ESUS, PSUS) is not modelled");
                }
                break;
        }
        return;
    }
}

void FlashController::change_stop(bool set) {
    if ((status_ & (kPgm | kErs)) != 0) {
        problem("STOP written during a program or erase sequence: ignored (manual: only when PGM and ERS are 0)");
        return;
    }
    if (set) {
        model_gap::warn(stop_mode, "flash: stop mode entered (MCR STOP), the array stays readable here");
    }
    status_ ^= kStop;
}

void FlashController::change_erase(bool set) {
    if (set && (status_ & (kStop | kPgm)) != 0) {
        problem("ERS set with STOP or PGM set: ignored (manual: only in the normal read state)");
        return;
    }
    if (!set && ((status_ & (kEhv | kEsus)) != 0 || (status_ & kDone) == 0)) {
        problem("ERS cleared with EHV or ESUS set or DONE clear: ignored (manual)");
        return;
    }
    status_ ^= kErs;
    interlocked_ = false;
}

void FlashController::change_program(bool set) {
    // (the manual allows a program while an erase is suspended)
    if (set && (status_ & (kStop | kErs)) != 0) {
        problem("PGM set with STOP or ERS set: ignored (manual; the suspend of an erase is not modelled)");
        return;
    }
    if (!set && ((status_ & kEhv) != 0 || (status_ & kDone) == 0)) {
        problem("PGM cleared with EHV set or DONE clear: ignored (manual)");
        return;
    }
    status_ ^= kPgm;
    interlocked_ = false;
}

void FlashController::change_high_voltage(bool set) {
    if (set) {
        if ((status_ & (kPgm | kErs)) == 0 || !interlocked_) {
            problem("EHV set without the interlock write of a program or an erase: ignored (manual)");
            return;
        }
        status_ |= kEhv;
        start_operation();
        return;
    }
    status_ &= ~kEhv;
    if (running_ != Operation::None) {
        abort_operation("EHV cleared before DONE");
    }
    // The next store begins another operation, with PGM or ERS still set (RM 13.4.2.3).
    interlocked_ = false;
}

// ---------------------------------------------------------------------- stores to the array

bool FlashController::takes_writes() const {
    return (status_ & (kPgm | kErs)) != 0;
}

void FlashController::array_write(uint32_t address, unsigned size, uint32_t value) {
    if (machine_ != nullptr) {
        sync(machine_->now());
    }
    if ((status_ & kEhv) != 0) {
        problem(fmt::format("store to the array at 0x{:06X} during a high-voltage operation: dropped (ambiguous: the "
                            "manual does not say)",
                            address));
        return;
    }
    if ((status_ & kErs) == 0) {
        program_write(address, size, value);
        return;
    }
    if (interlocked_) {
        problem(fmt::format("a second interlock write of an erase at 0x{:06X}: ignored (ambiguous: the manual asks for "
                            "one)",
                            address));
    }
    interlocked_ = true;
}

void FlashController::program_write(uint32_t address, unsigned size, uint32_t value) {
    if (size != 4 || address % 4 != 0) {
        problem(fmt::format("program write of {} bytes at 0x{:06X}: dropped (ambiguous: the manual allows aligned "
                            "words and doublewords)",
                            size, address));
        return;
    }
    const uint32_t word = address % kPageBytes / 4;
    const uint32_t page = address - address % kPageBytes;
    if (!interlocked_) {
        interlocked_ = true;
        page_address_ = page;
        page_words_written_ = 0;
    }
    if (page != page_address_) {
        problem(fmt::format("program write at 0x{:06X} outside the page 0x{:06X} of its interlock write: dropped "
                            "(ambiguous)",
                            address, page_address_));
        return;
    }
    page_words_[word] = value;
    page_words_written_ |= uint8_t(1u << word);
}

// ---------------------------------------------------------------------- the operation that runs

uint64_t FlashController::ticks(double seconds) const {
    return machine_ != nullptr ? uint64_t(seconds * double(machine_->cfg.tick_hz)) : 0;
}

uint64_t FlashController::next_event() const {
    return running_ != Operation::None ? done_at_ : kNever;
}

void FlashController::sync(uint64_t now) {
    if (running_ != Operation::None && now >= done_at_) {
        finish_operation();
    }
}

void FlashController::start_operation() {
    status_ &= ~kDone;
    running_ = (status_ & kErs) != 0 ? Operation::Erase : Operation::Program;
    running_seconds_ = running_ == Operation::Erase ? erase_duration() : program_duration();
    done_at_ = (machine_ != nullptr ? machine_->now() : 0) + ticks(running_seconds_);
}

void FlashController::finish_operation() {
    const bool erase = running_ == Operation::Erase;
    running_ = Operation::None;
    status_ |= kDone | kPeg;
    if (erase) {
        complete_erase();
        counts_.erase_seconds += running_seconds_;
        return;
    }
    complete_program();
    if ((status_ & kPeg) != 0) {
        counts_.program_seconds += running_seconds_;
    } else {
        counts_.failures++;
    }
}

void FlashController::abort_operation(const std::string& why) {
    running_ = Operation::None;
    status_ = (status_ | kDone) & ~kPeg;
    counts_.failures++;
    problem(why + ": the operation aborted, PEG clear (manual); the bytes left unchanged (ambiguous: the manual calls "
                  "them indeterminate)");
}

}  // namespace sim::sc560002
