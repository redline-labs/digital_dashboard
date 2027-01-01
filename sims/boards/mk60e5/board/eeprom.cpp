#include "mk60e5/board/eeprom.h"

#include <algorithm>
#include <cmath>

#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::mk60e5 {

using common::get_value;
using common::put_value;

namespace {

constexpr uint32_t kAddressMask = Eeprom::kSizeBytes - 1;
constexpr uint8_t kNoAnswer = 0xFF;  // the line floats high
constexpr uint8_t kErased = 0x00;

// The frames of a select.
constexpr int kOpcodeFrame = 0;
constexpr int kStatusFrame = 1;  // RDSR: from here on
constexpr int kAddressHighFrame = 1;
constexpr int kAddressLowFrame = 2;
constexpr int kFirstDataFrame = 3;

constexpr unsigned kBitsPerByte = 8;

// A cycle erases, then programs.
constexpr double kEraseShare = 0.5;
// How far a cycle that never ends is taken to be when the supply goes.
constexpr double kStuckProgress = 0.75;

bool has_address(Eeprom::Command command) {
    return command == Eeprom::Command::Read || command == Eeprom::Command::Write;
}

// Whether the frame is a data byte to the chip.
bool takes_data(Eeprom::Command command, int frame) {
    return (command == Eeprom::Command::Write && frame >= kFirstDataFrame) ||
           (command == Eeprom::Command::Wrsr && frame == kStatusFrame);
}

bool starts_cycle(Eeprom::Command command) {
    return command == Eeprom::Command::Write || command == Eeprom::Command::Wrsr;
}

bool changes_chip(Eeprom::Command command) {
    return starts_cycle(command) || command == Eeprom::Command::Wren || command == Eeprom::Command::Wrdi;
}

bool is_known(Eeprom::Command command) {
    return changes_chip(command) || command == Eeprom::Command::Read || command == Eeprom::Command::Rdsr;
}

}  // namespace

void Eeprom::set_cells(std::span<const uint8_t> image) {
    std::ranges::copy(image.first(std::min(image.size(), cells_.size())), cells_.begin());
}

uint32_t Eeprom::protected_from() const {
    switch (status_nv_ & (kStatusBp0 | kStatusBp1)) {
        case kStatusBp0: return kSizeBytes / 4 * 3;
        case kStatusBp1: return kSizeBytes / 2;
        case kStatusBp0 | kStatusBp1: return 0;
    }
    return kSizeBytes;
}

uint8_t Eeprom::status(uint64_t t) {
    settle(t);
    const bool in_cycle = busy(t);
    const bool latch = write_enable_latch_ || in_cycle;
    return uint8_t(status_nv_ | (latch ? kStatusWel : 0) | (in_cycle ? kStatusWip : 0));
}

// ------------------------------------------------------------------------------------------------------ the select

void Eeprom::begin() {
    settle(clock_.now());
    if (cycle_.active && is_stuck_now()) {
        cycle_.stuck = true;
    }
    select_rise_ = 0;
    instruction_ = {};
}

void Eeprom::start_instruction(uint8_t opcode) {
    instruction_.command = Command(opcode);
    if (!is_known(instruction_.command)) {
        static model_gap::Once<256> gap;
        model_gap::warn(gap, opcode, "eeprom: instruction 0x{:02x} not recognised, ignored (the replies stay 0xFF)",
                        opcode);
    }
    if (busy(clock_.now()) && instruction_.command != Command::Rdsr) {
        instruction_.ignored = true;
        counts_.ignored_busy++;
    }
}

uint32_t Eeprom::xfer(uint32_t word, unsigned bits) {
    const auto byte = uint8_t(word);
    const int frame = instruction_.frames++;
    instruction_.bits += bits;
    if (frame == kOpcodeFrame) {
        start_instruction(byte);
        return kNoAnswer;
    }

    const Command command = instruction_.command;
    if (has_address(command) && frame < kFirstDataFrame) {
        static_assert(kAddressHighFrame < kAddressLowFrame && kAddressLowFrame < kFirstDataFrame);
        const uint32_t part = frame == kAddressHighFrame ? uint32_t(byte) << 8 : byte;
        instruction_.address = (instruction_.address | part) & kAddressMask;
        return kNoAnswer;
    }
    if (takes_data(command, frame)) {
        instruction_.data.push_back(byte);
        return kNoAnswer;
    }
    if (instruction_.ignored) {
        return kNoAnswer;
    }
    if (command == Command::Rdsr) {
        return status(clock_.now());
    }
    return command == Command::Read ? read_next() : kNoAnswer;
}

uint32_t Eeprom::read_next() {
    const uint8_t cell = cells_[instruction_.address];
    instruction_.address = (instruction_.address + 1) & kAddressMask;
    reads_++;
    return cell;
}

bool Eeprom::select_rose_at_the_end() const {
    if (instruction_.command == Command::Write) {
        return instruction_.bits % kBitsPerByte == 0;
    }
    return instruction_.bits == (instruction_.command == Command::Wrsr ? 2 * kBitsPerByte : kBitsPerByte);
}

Eeprom::Outcome Eeprom::outcome() const {
    const Command command = instruction_.command;
    if (instruction_.ignored) {
        return Outcome::Busy;
    }
    if (starts_cycle(command) && instruction_.data.empty()) {
        return Outcome::NoData;
    }
    if (!select_rose_at_the_end()) {
        return Outcome::Framing;
    }
    if (starts_cycle(command) && !write_enable_latch_) {
        return Outcome::NoWel;
    }
    if ((command == Command::Write && instruction_.address >= protected_from()) ||
        (command == Command::Wrsr && status_register_locked())) {
        return Outcome::Protected;
    }
    return Outcome::Ok;
}

const char* Eeprom::name_of(Outcome outcome) {
    switch (outcome) {
        case Outcome::Ok: return "ok";
        case Outcome::Busy: return "busy";
        case Outcome::NoWel: return "nowel";
        case Outcome::Protected: return "protect";
        case Outcome::NoData: return "nodata";
        case Outcome::Framing: return "framing";
    }
    return "";
}

void Eeprom::end() {
    const Command command = instruction_.command;
    if (!changes_chip(command)) {
        return;
    }
    const Outcome result = outcome();
    if (on_command) {
        on_command(uint8_t(command), command == Command::Write ? instruction_.address : 0, instruction_.data.data(),
                   int(instruction_.data.size()), name_of(result));
    }
    switch (result) {
        case Outcome::Ok:
            if (starts_cycle(command)) {
                start_cycle();
            } else {
                write_enable_latch_ = command == Command::Wren;
            }
            return;
        case Outcome::NoWel: counts_.refused_wel++; return;
        case Outcome::Protected: counts_.refused_protect++; return;
        case Outcome::Busy:
        case Outcome::NoData:
        case Outcome::Framing: return;
    }
}

// ------------------------------------------------------------------------------------------------- the write cycle

bool Eeprom::is_stuck_now() const {
    return stuck_from_ >= 0 && clock_.connected() && clock_.seconds() >= stuck_from_;
}

// What the WRITE or WRSR clocked in will do. Of more bytes than a page has, the last one for each place counts.
Eeprom::Cycle Eeprom::cycle_of_instruction() const {
    Cycle cycle;
    if (instruction_.command == Command::Wrsr) {
        cycle.status_write = true;
        cycle.status = instruction_.data.front() & kStatusNonVolatileMask;
        return cycle;
    }
    cycle.address = instruction_.address;
    cycle.count = std::min<uint64_t>(instruction_.data.size(), kPageBytes);
    for (size_t k = 0; k < instruction_.data.size(); k++) {
        cycle.bytes[k % kPageBytes] = instruction_.data[k];
    }
    return cycle;
}

void Eeprom::start_cycle() {
    cycle_ = cycle_of_instruction();
    cycle_.active = true;
    cycle_.stuck = is_stuck_now();
    cycle_.start = std::max(clock_.now(), select_rise_);
    cycle_.end = cycle_.start + uint64_t(std::llround(write_cycle_s_ * double(clock_.hz())));
    counts_.cycles++;
    counts_.writes += cycle_.count;
    counts_.wrsr += cycle_.status_write ? 1 : 0;
    if (!clock_.connected()) {
        settle(cycle_.start);
    }
    if (on_cycle) {
        on_cycle(cycle_.start, cycle_.end, cycle_.status_write ? std::nullopt : std::optional(cycle_.address));
    }
}

void Eeprom::settle(uint64_t t) {
    if (!cycle_.active || busy(t)) {
        return;
    }
    if (cycle_.status_write) {
        status_nv_ = cycle_.status;
    }
    for (uint64_t k = 0; k < cycle_.count; k++) {
        cells_[cycle_.address_of(k)] = cycle_.bytes[k];
    }
    cycle_.active = false;
    write_enable_latch_ = false;
}

void Eeprom::power_fail(uint64_t t) {
    settle(t);
    if (cycle_.active) {
        counts_.cut++;
        // The supply can go at a time before the select's rise, which the master told ahead.
        const uint64_t passed = t > cycle_.start ? t - cycle_.start : 0;
        const uint64_t length = cycle_.end - cycle_.start;
        cut_write(cycle_.stuck ? kStuckProgress : length == 0 ? 1.0 : double(passed) / double(length));
    }
    power_up();
}

// The cells after the fraction `progress` of a cycle. Nothing for a status write, which has no bytes.
void Eeprom::cut_write(double progress) {
    const bool erasing = progress < kEraseShare;
    const double of_phase = (erasing ? progress : progress - kEraseShare) / kEraseShare;
    const double reached = double(cycle_.count) * of_phase;
    const auto erased = erasing ? uint64_t(std::ceil(reached)) : cycle_.count;
    const auto programmed = erasing ? 0 : uint64_t(std::floor(reached));
    for (uint64_t k = 0; k < erased; k++) {
        cells_[cycle_.address_of(k)] = k < programmed ? cycle_.bytes[k] : kErased;
    }
}

void Eeprom::power_up() {
    write_enable_latch_ = false;
    cycle_ = {};
}

// ------------------------------------------------------------------------------------------------------- snapshots

void Eeprom::save(std::vector<uint8_t>& out) const {
    out.insert(out.end(), cells_.begin(), cells_.end());
    put_value(out, status_nv_);
    put_value(out, write_enable_latch_);
    put_value(out, wp_pin_);
    put_value(out, cycle_);
    put_value(out, counts_);
    put_value(out, reads_);
}

void Eeprom::load(const uint8_t*& in) {
    std::copy_n(in, cells_.size(), cells_.begin());
    in += cells_.size();
    get_value(in, status_nv_);
    get_value(in, write_enable_latch_);
    get_value(in, wp_pin_);
    get_value(in, cycle_);
    get_value(in, counts_);
    get_value(in, reads_);
}

}  // namespace sim::mk60e5
