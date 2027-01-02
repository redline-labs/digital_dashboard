#include "sc560002/qspi.h"

#include <algorithm>
#include <bit>
#include <utility>

#include <spdlog/spdlog.h>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "mcore/machine.h"
#include "sc560002/lanes.h"

namespace sim::sc560002 {

using common::get_value;
using common::put_value;
namespace bus_note = mcore::bus_note;

namespace {

constexpr uint32_t kModuleControl = 0x00;
constexpr uint32_t kBaud = 0x02;
constexpr uint32_t kDivisor = 0x03;
constexpr uint32_t kSckDelay = 0x04;
constexpr uint32_t kTransferDelay = 0x06;
constexpr uint32_t kQueueControl = 0x08;
constexpr uint32_t kSecondQueueControl = 0x0A;  // a second queue, which the model does not run
constexpr uint32_t kQueuePointers = 0x0C;
constexpr uint32_t kSecondQueuePointers = 0x0E;
constexpr uint32_t kStatus = 0x10;
constexpr uint32_t kSecondStatus = 0x12;
constexpr uint32_t kRegister14 = 0x14;
constexpr uint32_t kRegister1C = 0x1C;
constexpr uint32_t kRegister1E = 0x1E;
constexpr uint32_t kTransmitRam = 0x400;
constexpr uint32_t kReceiveRam = 0x440;
constexpr uint32_t kCommandRam = 0x480;

constexpr uint16_t kModuleRuns = 0x8000;
constexpr uint16_t kModuleBit14 = 0x4000;
constexpr uint16_t kQueueStart = 0x8000;
constexpr uint16_t kQueueBit9 = 0x0200;

constexpr uint16_t kStatusDone = 0x0200;
constexpr uint16_t kStatusFrameEnded = 0x0100;
constexpr uint16_t kStatusFlags = kStatusDone | kStatusFrameEnded;
constexpr uint16_t kStatusState = 0xF000;
constexpr uint16_t kStateRunning = 0xE000;
constexpr uint16_t kStateArmed = 0x8000;

constexpr uint32_t kEntryMask = 0x1F;
constexpr uint16_t kPointerMask = 0x1F1F;
constexpr uint16_t kSckDelayMask = 0x7F;
constexpr uint16_t kTransferDelayMask = 0x1FF;

// What a queue takes beyond its frames, in system clocks: once, and between one frame and the next (in thirds). Both
// fit the durations measured on a unit.
constexpr uint64_t kQueueClocks = 8;
constexpr uint64_t kFrameGapThirds = 10;
// A command's delays count in steps of this many system clocks; the one after the frame is this much shorter.
constexpr uint64_t kSckDelayClocks = 4;
constexpr uint64_t kTransferDelayClocks = 32;
constexpr uint64_t kTransferDelayOffset = 5;

constexpr uint32_t kReadsAfterFirstFrame = 2;

constexpr uint32_t bit_mask(unsigned bits) {
    return (1u << bits) - 1;
}

// An entry of the command RAM.
class Command {
   public:
    explicit Command(uint32_t bits) : bits_(bits) {
    }

    uint32_t raw() const {
        return bits_;
    }
    // The select pins are active low, and so is the field.
    uint8_t select_mask() const {
        return uint8_t(~bits_);
    }
    unsigned frame_bits() const {
        const unsigned bits = (bits_ >> 16) & 0xF;
        return bits ? bits : 16;
    }
    bool keeps_select() const {
        return (bits_ & kKeepSelect) != 0;
    }
    // Bits that are set and no part of the model reads.
    uint32_t unmodelled_bits() const {
        return bits_ & ~kModelled;
    }

    // The frame's system clocks: bits + 0.5 bit times of 2^(prescaler + 1) x divisor. With DSCK the half bit before the
    // clock is the register's delay instead, and DT adds one after the frame.
    uint64_t clocks(uint32_t divisor, uint16_t sck_delay, uint16_t transfer_delay) const {
        const uint32_t prescaler = (bits_ >> 24) & 3;
        const uint64_t half_bit = (uint64_t(1) << prescaler) * std::max<uint32_t>(divisor, 1);
        uint64_t clocks = 2 * frame_bits() * half_bit;
        clocks += (bits_ & kDsck) ? kSckDelayClocks * (sck_delay ? sck_delay : kSckDelayMask + 1u) : half_bit;
        if (bits_ & kDt) {
            clocks += kTransferDelayClocks * (transfer_delay ? transfer_delay : kTransferDelayMask + 1u) -
                      kTransferDelayOffset;
        }
        return clocks;
    }

   private:
    static constexpr uint32_t kNoEffect = 0x8000'0000;  // measured
    static constexpr uint32_t kKeepSelect = 0x4000'0000;
    static constexpr uint32_t kDt = 0x2000'0000;
    static constexpr uint32_t kDsck = 0x1000'0000;
    static constexpr uint32_t kPrescaler = 0x0300'0000;
    static constexpr uint32_t kFrameBits = 0x000F'0000;
    static constexpr uint32_t kSelects = 0x0000'00FF;
    static constexpr uint32_t kModelled =
        kNoEffect | kKeepSelect | kDt | kDsck | kPrescaler | kFrameBits | kSelects;

    uint32_t bits_;
};

// How long a queue has taken so far.
struct QueueTime {
    uint64_t start;
    uint64_t ticks_per_clock;
    uint64_t clocks = kQueueClocks;
    uint64_t gap_thirds = 0;

    uint64_t now() const {
        return start + clocks * ticks_per_clock + gap_thirds * ticks_per_clock / 3;
    }
};

// Registers the model has, or that only set the pins (+0x16 to +0x1B).
bool is_understood(uint32_t offset) {
    switch (offset - offset % 2) {
        case kModuleControl:
        case kBaud:
        case kSckDelay:
        case kTransferDelay:
        case kQueueControl:
        case kQueuePointers:
        case kSecondQueuePointers:
        case kStatus:
        case 0x16:
        case 0x18:
        case 0x1A: return true;
        default: return false;
    }
}

// A write that may mean something the model does not do. Clearing +0x0A, +0x1C and +0x1E, and +0x14 := 0x80 before a
// transfer, are what programs do at their start and need nothing of it.
bool is_unclear_write(uint32_t offset, unsigned size, uint32_t value) {
    if (is_understood(offset)) {
        return false;
    }
    switch (offset - offset % 2) {
        case kSecondQueueControl:
        case kRegister1C:
        case kRegister1E: return value != 0;
        default: break;
    }
    return !(offset == kRegister14 && size == 2 && value == 0x80);
}

constexpr size_t kRegisterHalfwords = kTransmitRam / 2;
model_gap::Once<kRegisterHalfwords> unclear_write;
model_gap::Once<kRegisterHalfwords> unclear_read;
model_gap::Once<1> queue_bit_9;
model_gap::Once<32> unclear_command_bit;
model_gap::Once<256> unattached_select;

void note_command_bits(const Command& command) {
    for (uint32_t bits = command.unmodelled_bits(); bits != 0; bits &= bits - 1) {
        const unsigned bit = unsigned(std::countr_zero(bits));
        model_gap::warn(unclear_command_bit, bit, "qspi: command word bit {} set (command 0x{:08X}), function unclear",
                        bit, command.raw());
    }
}

}  // namespace

// ---- chips

const Qspi::Chip* Qspi::chip_at(uint8_t select_mask) const {
    const auto at = std::ranges::find(chips_, select_mask, &Chip::select_mask);
    return at == chips_.end() ? nullptr : &*at;
}

SpiSlave* Qspi::dev(uint8_t select_mask) const {
    const Chip* const at = chip_at(select_mask);
    return at ? at->chip.get() : nullptr;
}

void Qspi::set_tap(uint8_t select_mask, SpiTap tap) {
    if (tap) {
        taps_[select_mask] = std::move(tap);
    } else {
        taps_.erase(select_mask);
    }
}

// ---- status

// Without a machine every time has passed.
uint64_t Qspi::now() const {
    return machine_ ? machine_->now() : ~uint64_t(0);
}

bool Qspi::module_runs() const {
    return (registers_.get16(kModuleControl) & kModuleRuns) != 0;
}

bool Qspi::armed() const {
    return module_runs() && (registers_.get16(kQueueControl) & kQueueBit9) != 0;
}

// Each frame whose time has passed shows its entry's number and sets bit 8, the last one bit 9 too.
void Qspi::update_status() {
    uint16_t status = registers_.get16(kStatus);
    if (running()) {
        const uint64_t time = now();
        const uint32_t first = uint32_t(registers_.get16(kQueuePointers) >> 8);
        while (frames_ended_ < frame_count_ && time >= frame_ends_[frames_ended_]) {
            const bool last = frames_ended_ + 1 == frame_count_;
            if (last && reads_until_done_ != 0) {
                break;
            }
            status = uint16_t((status & ~kEntryMask) | ((first + frames_ended_) & kEntryMask));
            status |= last ? kStatusFlags : kStatusFrameEnded;
            frames_ended_++;
        }
        if (frames_ended_ == frame_count_) {
            done_at_ = 0;
        }
    }
    const uint16_t state = running() ? kStateRunning : armed() ? kStateArmed : uint16_t(0);
    registers_.put16(kStatus, uint16_t((status & ~kStatusState) | state));
}

uint64_t Qspi::read_stable_until(uint32_t offset, unsigned size) const {
    if (offset != kStatus || size != 2) {
        return 0;
    }
    if (reads_until_done_ != 0 && frames_ended_ != 0) {
        return 0;  // each read counts
    }
    return running() ? frame_ends_[frames_ended_] : kNever;
}

uint32_t Qspi::read(uint32_t offset, unsigned size) {
    if (offset < kTransmitRam && !is_understood(offset)) {
        model_gap::warn(unclear_read, offset / 2,
                        "qspi: read ({} bytes) of register +0x{:02X}, function unclear (last value written)", size,
                        offset);
    }
    update_status();
    const bool of_status = within(offset, kStatus, 2);
    if (of_status && reads_until_done_ != 0 && frames_ended_ != 0 && --reads_until_done_ == 0) {
        if (!held_past_queue_) {
            release_held_select();
        }
        update_status();
    }
    return registers_.get(offset, size);
}

// ---- writes

void Qspi::write(uint32_t offset, unsigned size, uint32_t value) {
    if (within(offset, kStatus, 2)) {
        write_status(offset, size, value);
        return;
    }
    if (offset >= kRegisterFileSize) {
        bus_note::beyond_registers();
        return;
    }
    if (offset < kTransmitRam && is_unclear_write(offset, size, value)) {
        model_gap::warn(unclear_write, offset / 2,
                        "qspi: write 0x{:x} ({} bytes) to register +0x{:02X}, function unclear (stored only)", value,
                        size, offset);
    }
    store(offset, size, value);
    if (overlaps(offset, size, kQueueControl, 2)) {
        write_queue_control();
    }
}

// Writing 1 clears a flag, whatever the state; of an access that runs past the register the bytes in it count.
void Qspi::write_status(uint32_t offset, unsigned size, uint32_t value) {
    update_status();
    const uint32_t status = registers_.get16(kStatus);
    const uint32_t flags = status & kStatusFlags;
    registers_.put16(kStatus, uint16_t((status ^ flags) | lane_clear(flags, 2, offset - kStatus, size, value)));
}

// Stores the bytes as the registers take them, each with its own width and its own lock.
void Qspi::store(uint32_t offset, unsigned size, uint32_t value) {
    update_status();
    const bool was_running = running();
    const bool baud_locked = was_running || armed();
    const uint16_t baud_before = registers_.get16(kBaud);
    const uint16_t pointers_before = registers_.get16(kQueuePointers);
    registers_.put(offset, size, value);

    const auto keep_bits = [this](uint32_t halfword, uint16_t mask) {
        registers_.put16(halfword, uint16_t(registers_.get16(halfword) & mask));
    };
    keep_bits(kSckDelay, kSckDelayMask);
    keep_bits(kTransferDelay, kTransferDelayMask);
    keep_bits(kQueuePointers, kPointerMask);
    keep_bits(kSecondQueuePointers, kPointerMask);
    keep_bits(kSecondStatus, 0);

    if (baud_locked) {
        registers_.put16(kBaud, baud_before);
    }
    if (was_running) {
        registers_.put16(kQueuePointers, pointers_before);
    }
    if (overlaps(offset, size, kModuleControl, 2)) {
        registers_.put16(kModuleControl, uint16_t(registers_.get16(kModuleControl) | kModuleBit14));
        if (!module_runs()) {
            done_at_ = 0;  // a queue in progress stops, and is never done
        }
        update_status();
    }
}

void Qspi::write_queue_control() {
    const uint16_t control = registers_.get16(kQueueControl);
    if (control & kQueueBit9) {
        model_gap::warn(queue_bit_9,
                        "qspi: QUEUE_CTL (+0x08) bit 9 set (QUEUE_CTL 0x{:04X}): while the module runs it locks the "
                        "baud register, its other effects are unknown",
                        control);
    }
    registers_.put16(kQueueControl, uint16_t(control & ~kQueueStart));
    update_status();
    if ((control & kQueueStart) && !start_is_refused()) {
        run_queue();
    }
}

// A start that the part ignores. A program that then polls for the done bit hangs, or reads the last queue's replies.
bool Qspi::start_is_refused() const {
    const double seconds = machine_ ? machine_->seconds() : 0.0;
    const uint16_t status = registers_.get16(kStatus);
    if (!module_runs()) {
        SPDLOG_ERROR(
            "qspi: queue started with the module stopped (MODULE_CTL 0x{:04X}, QUEUE_CTL 0x{:04X}) at {:.6f} s: the "
            "queue does not run",
            registers_.get16(kModuleControl), registers_.get16(kQueueControl), seconds);
        return true;
    }
    if (status & kStatusDone) {
        SPDLOG_ERROR(
            "qspi: queue started with the done bit of the last one set (STATUS 0x{:04X}) at {:.6f} s: the queue does "
            "not run",
            status, seconds);
        return true;
    }
    if (running()) {
        SPDLOG_ERROR("qspi: queue started while one runs (STATUS 0x{:04X}) at {:.6f} s: the start is ignored", status,
                     seconds);
        return true;
    }
    return false;
}

bool Qspi::write_reaches_other_devices(uint32_t offset) const {
    // of an access of up to four bytes
    return overlaps(offset, 4, kQueueControl, 2);
}

// ---- the queue

// A frame with the chip selected now, or with none: the line then floats high.
uint16_t Qspi::exchange(Selection& selection, uint16_t word, unsigned bits) {
    uint32_t reply = bit_mask(bits);
    if (selection.chip) {
        reply = selection.chip->xfer(word, bits) & bit_mask(bits);
        if (const auto tap = taps_.find(selection.mask); tap != taps_.end()) {
            reply = tap->second(reply, machine_ ? machine_->now() : 0) & bit_mask(bits);
        }
    }
    selection.out.push_back(word);
    selection.in.push_back(uint16_t(reply));
    return uint16_t(reply);
}

void Qspi::release(Selection& selection, uint64_t rises_at, bool hold) {
    if (selection.chip && hold) {
        held_select_ = selection.mask;
    } else if (selection.chip) {
        selection.chip->select_rises_at(rises_at);
        selection.chip->end();
    }
    if (on_transaction && selection.mask != 0) {
        on_transaction(selection.mask, selection.out, selection.in);
    }
    selection = {};
}

void Qspi::release_held_select() {
    reads_until_done_ = 0;
    held_past_queue_ = false;
    if (SpiSlave* const chip = held_select_ ? dev(held_select_) : nullptr) {
        held_select_ = 0;
        chip->end();
    }
}

void Qspi::run_queue() {
    if (reads_until_done_ != 0) {
        release_held_select();  // of a queue whose end was never read
    }
    if (held_past_queue_) {  // by its last entry: it rises with the next queue (measured)
        if (SpiSlave* const chip = dev(held_select_)) {
            chip->select_rises_at(machine_ ? machine_->now() : 0);
        }
        release_held_select();
    }

    const uint32_t divisor = registers_.get(kDivisor, 1);
    const uint16_t sck_delay = registers_.get16(kSckDelay);
    const uint16_t transfer_delay = registers_.get16(kTransferDelay);
    const uint16_t pointers = registers_.get16(kQueuePointers);
    const uint32_t first = uint32_t(pointers >> 8);
    const uint32_t count = ((pointers - first) & kEntryMask) + 1;  // past the last entry the queue goes on at entry 0
    const auto command_of = [this](uint32_t entry) { return Command(registers_.get32(kCommandRam + 4 * entry)); };

    const uint8_t first_mask = command_of(first).select_mask();
    const Chip* const first_chip = chip_at(first_mask);
    const bool holds_select = count >= 2 && first_chip && first_chip->release == SelectRelease::WhenDoneIsRead;

    QueueTime time{.start = machine_ ? machine_->now() : 0,
                   .ticks_per_clock = machine_ ? machine_->ticks_per_core_cycle() : 1};
    Selection selection;
    const auto release_selection = [&](bool keep = false) {
        held_past_queue_ = keep && selection.chip;
        release(selection, time.now(), held_past_queue_ || (holds_select && selection.mask == first_mask));
    };

    for (uint32_t i = 0; i < count; i++) {
        const uint32_t entry = (first + i) & kEntryMask;
        const Command command = command_of(entry);
        const uint8_t mask = command.select_mask();
        note_command_bits(command);

        if (mask != selection.mask) {
            release_selection();
            selection.mask = mask;
            selection.chip = dev(mask);
            if (selection.chip) {
                selection.chip->begin();
            }
        }
        if (!selection.chip) {
            model_gap::warn(unattached_select, mask,
                            "qspi: frame to chip-select mask 0x{:02X} with no chip attached (command 0x{:08X}, queue "
                            "entry {} of {})",
                            mask, command.raw(), entry, count);
        }

        const uint16_t word = uint16_t(registers_.get16(kTransmitRam + 2 * entry) & bit_mask(command.frame_bits()));
        registers_.put16(kReceiveRam + 2 * entry, exchange(selection, word, command.frame_bits()));
        frames[mask]++;

        time.clocks += command.clocks(divisor, sck_delay, transfer_delay);
        time.gap_thirds += i ? kFrameGapThirds : 0;
        frame_ends_[i] = std::max<uint64_t>(time.now(), 1);  // (0 is no queue)
        if (!command.keeps_select() || i + 1 == count) {
            release_selection(command.keeps_select());
        }
    }

    reads_until_done_ = holds_select ? kReadsAfterFirstFrame : 0;
    frame_count_ = uint8_t(count);
    frames_ended_ = 0;
    done_at_ = frame_ends_[count - 1];
    update_status();
}

// ---- reset, snapshots

void Qspi::reset() {
    release_held_select();
    registers_.fill(0);
    registers_.put16(kModuleControl, kModuleBit14);
    frame_ends_.fill(0);
    frame_count_ = 0;
    frames_ended_ = 0;
    done_at_ = 0;
}

void Qspi::save(std::vector<uint8_t>& out) const {
    registers_.save(out);
    put_value(out, reads_until_done_);
    put_value(out, frame_ends_);
    put_value(out, frame_count_);
    put_value(out, frames_ended_);
    put_value(out, done_at_);
    put_value(out, held_select_);
    put_value(out, held_past_queue_);
    for (const Chip& attached : chips_) {
        attached.chip->save(out);
    }
}

void Qspi::load(const uint8_t*& in) {
    registers_.load(in);
    get_value(in, reads_until_done_);
    get_value(in, frame_ends_);
    get_value(in, frame_count_);
    get_value(in, frames_ended_);
    get_value(in, done_at_);
    get_value(in, held_select_);
    get_value(in, held_past_queue_);
    for (const Chip& attached : chips_) {
        attached.chip->load(in);
    }
}

}  // namespace sim::sc560002
