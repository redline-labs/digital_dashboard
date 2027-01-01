#include "gz60/monitor.h"

#include <algorithm>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::gz60 {

using hc08::Region;
namespace ccr = hc08::ccr;

namespace {

constexpr uint8_t kNoOpcode = 0x82;
constexpr uint16_t kResetEntry = 0xFF00;
constexpr uint16_t kSwiEntry = 0xFF75;

// The ROM's byte of RAM, and where it goes if PTA0 is held low after the code.
constexpr uint16_t kStatus = 0x0040;
constexpr uint8_t kStatusPassed = 0x40;
constexpr uint16_t kRamProgram = 0x0041;

constexpr uint16_t kPortA = 0x0000;
constexpr uint16_t kDirectionA = 0x0004;

// A bit is one if enough of these samples, one every 10 cycles, are.
constexpr uint8_t kSamples = 24;
constexpr uint8_t kSamplesForOne = 18;
constexpr uint32_t kSampleCycles = 10;
constexpr uint32_t kToFirstSample = 25;
constexpr uint32_t kAfterLastSample = 14;

constexpr uint32_t kPollCycles = 5;
constexpr uint32_t kToStartBit = 553;  // two bits of idle line before sending
constexpr uint32_t kAfterStopBit = 275;
constexpr uint32_t kToBreak = 559;
constexpr uint32_t kBreakCycles = 2783;
constexpr uint8_t kBitsToCancel = 11;

model_gap::Once<1> rom_entered;
model_gap::Once<1> parallel;

}  // namespace

Monitor::Monitor(hc08::Machine& machine, Ports& ports, Cop& cop, Cgm& cgm)
    : common::Timed("monitor", common::Timing::Timed), m_(machine), ports_(ports), cop_(cop), cgm_(cgm) {
    std::fill(m_.mem.bytes.begin() + kRom, m_.mem.bytes.begin() + kRomEnd, kNoOpcode);
    m_.mem.bytes[kVectors] = uint8_t(kSwiEntry >> 8);
    m_.mem.bytes[kVectors + 1] = uint8_t(kSwiEntry & 0xFF);
    m_.mem.bytes[kVectors + 2] = uint8_t(kResetEntry >> 8);
    m_.mem.bytes[kVectors + 3] = uint8_t(kResetEntry & 0xFF);
    m_.rom_entered = [this](uint16_t pc) { return enter(pc); };
}

void Monitor::run_rom(std::span<const uint8_t> rom) {
    if (rom.size() != kRomEnd - kRom) {
        throw std::runtime_error("the GZ60's monitor ROM is 352 bytes, $FE20-$FF7F");
    }
    std::ranges::copy(rom, m_.mem.bytes.begin() + kRom);
    never_hide_flash();
}

void Monitor::never_hide_flash() {
    never_hide_ = true;
    apply();
}

// --------------------------------------------------------------------------------------------------- the hardware

std::optional<Monitor::Entry> Monitor::entry_conditions() const {
    const uint8_t a = ports_.input(Port::A);
    const uint8_t b = ports_.input(Port::B);
    if ((a & 0x03) != 0x01) {
        return std::nullopt;  // PTA0 high, PTA1 low: with either way in
    }
    if (test_voltage_) {
        return (b & 0x03) == 0x01 ? std::optional(Entry::Normal) : std::nullopt;
    }
    const bool blank = m_.mem.bytes[0xFFFE] == 0xFF && m_.mem.bytes[0xFFFF] == 0xFF;
    return blank ? std::optional(Entry::Forced) : std::nullopt;
}

void Monitor::set_test_voltage(bool on) {
    test_voltage_ = on;
    cop_.hold(entry_ == Entry::Forced || (entry_ == Entry::Normal && test_voltage_));
}

void Monitor::reset() {
    if (m_.reset_cause() == hc08::ResetCause::PowerOn) {
        unlocked_ = false;
    }
    entry_ = entry_conditions().value_or(Entry::User);
    phase_ = Phase::Off;
    // PTB4 low takes a divider by two out of the clock, but only on the way in with the high voltage
    cgm_.set_half_divided(entry_ == Entry::Normal && (ports_.input(Port::B) & 0x10) == 0);
    apply();
    if (active()) {
        SPDLOG_INFO("monitor mode entered ({})", entry_ == Entry::Forced ? "the reset vector is blank" : "high voltage on IRQ");
    }
}

// What the mode changes outside this module.
void Monitor::apply() {
    m_.set_vector_page(active() ? kVectors : 0xFFFC);
    m_.hide_flash(active() && !unlocked_ && !never_hide_, kHidden);
    set_test_voltage(test_voltage_);
}

// --------------------------------------------------------------------------------------------------- getting in

bool Monitor::enter(uint16_t pc) {
    at_ = m_.now();
    if (active() && pc == kResetEntry) {
        after(14 + 5);
        if ((ports_.input(Port::A) & 0x02) != 0) {
            model_gap::warn(parallel, "monitor: PTA1 high selects the code at $1E00, going on over PTA0");
        }
        m_.write(kPortA, uint8_t(m_.read(kPortA) & ~1));
        m_.write(kStatus, 0x3C);
        m_.cpu.hx = kCode;  // where in the code it is, and what a command finds there if the code breaks off
        next_code_byte(true);
        return true;
    }
    if (active() && pc == kSwiEntry) {
        drive(false);
        push(m_.cpu.h());
        m_.write(kPortA, uint8_t(m_.read(kPortA) & ~1));
        send_break(15);
        return true;
    }
    model_gap::warn(rom_entered, "monitor: the program went to ${:04x}, in the monitor ROM", pc);
    return false;
}

// --------------------------------------------------------------------------------------------------- the line

void Monitor::drive(bool low) {
    const uint8_t direction = m_.read(kDirectionA);
    m_.write(kDirectionA, uint8_t(low ? direction | 1 : direction & ~1));
}

void Monitor::receive(uint32_t cycles, Want want) {
    want_ = want;
    phase_ = Phase::StartBit;
    after(cycles + kPollCycles);
}

void Monitor::sample_bit(uint32_t cycles) {
    samples_ = 0;
    highs_ = 0;
    phase_ = Phase::Sample;
    after(cycles + kToFirstSample);
}

void Monitor::send(uint32_t cycles, uint8_t byte, Sent then) {
    byte_ = byte;
    then_ = then;
    bit_ = 0;
    phase_ = Phase::LineIdle;
    after(cycles + 6 + kPollCycles);
}

void Monitor::send_break(uint32_t cycles) {
    m_.cpu.set_x(0);  // the ROM times it with X, and does not put it back
    phase_ = Phase::BreakIdle;
    after(cycles + kPollCycles);
}

// Before a command does anything the host has 11 bits of time to call it off, by pulling the line low.
void Monitor::wait_for_cancel(uint32_t cycles) {
    sampling_ = Sampling::Cancel;
    bit_ = 0;
    sample_bit(cycles + 8);
}

void Monitor::act(uint32_t cycles, Act what) {
    act_ = what;
    phase_ = Phase::Act;
    after(cycles);
}

void Monitor::sync(uint64_t now) {
    while (phase_ != Phase::Off && at_ <= now) {
        step();
    }
}

void Monitor::step() {
    switch (phase_) {
        case Phase::Off:
            return;
        case Phase::StartBit:
            if (line()) {
                after(kPollCycles);
            } else {
                sampling_ = Sampling::Byte;
                bit_ = 0;
                sample_bit(4);
            }
            return;
        case Phase::Sample:
            highs_ = uint8_t(highs_ + (line() ? 1 : 0));
            if (++samples_ < kSamples) {
                after(kSampleCycles);
            } else {
                after(kAfterLastSample);
                sampled(highs_ >= kSamplesForOne);
            }
            return;
        case Phase::LineIdle:
            if (line()) {
                phase_ = Phase::Edge;
                after(kToStartBit);
            } else {
                after(kPollCycles);
            }
            return;
        case Phase::Edge: {
            // the start bit, eight of data, the stop bit
            const bool high = bit_ == 9 || (bit_ > 0 && ((byte_ >> (bit_ - 1)) & 1) != 0);
            drive(!high);
            if (++bit_ < 10) {
                after(kCyclesPerBit);
            } else {
                after(kAfterStopBit);
                sent();
            }
            return;
        }
        case Phase::BreakIdle:
            if (line()) {
                phase_ = Phase::BreakStart;
                after(kToBreak);
            } else {
                after(kPollCycles);
            }
            return;
        case Phase::BreakStart:
            drive(true);
            phase_ = Phase::BreakEnd;
            after(kBreakCycles);
            return;
        case Phase::BreakEnd:
            drive(false);
            receive(9, Want::Opcode);
            return;
        case Phase::Act:
            do_act();
            return;
    }
}

void Monitor::sampled(bool one) {
    if (sampling_ == Sampling::Cancel) {
        if (!one) {
            send_break(5);
        } else if (++bit_ < kBitsToCancel) {
            sample_bit(10);
        } else {
            after(12);
            execute();
        }
        return;
    }
    if (bit_ == 0) {
        if (one) {  // a glitch, no start bit
            phase_ = Phase::StartBit;
            after(3 + kPollCycles);
            return;
        }
        bit_ = 1;
        sample_bit(9);
    } else if (bit_ <= 8) {
        byte_ = uint8_t((byte_ >> 1) | (one ? 0x80 : 0));
        bit_++;
        sample_bit(9);
    } else if (one) {
        send(3, byte_, Sent::Echo);
    } else {
        after(7);
        received(false);
    }
}

void Monitor::sent() {
    switch (then_) {
        case Sent::Echo: received(true); return;
        case Sent::FirstOfTwo: act(4, Act::LoadSecond); return;
        case Sent::StackHigh: send(8, m_.cpu.x(), Sent::Last); return;
        case Sent::Last: receive(7, Want::Opcode); return;
    }
}

// --------------------------------------------------------------------------------------------------- the security code

// Once a byte was wrong the others are still taken, but no longer compared.
void Monitor::next_code_byte(bool matches) {
    if (m_.cpu.hx < kCode + 8) {
        receive(14, matches ? Want::Code : Want::RestOfCode);
        return;
    }
    uint8_t status = m_.read(kStatus);
    if (matches) {
        after(4 + 5);
        // Five zeros or more in the code, and it does not count: bit 3 is gone from the $3C they were taken off.
        if ((status & 0x08) != 0) {
            after(8);
            status |= kStatusPassed;
            unlocked_ = true;
            apply();
        }
    } else {
        after(4);
    }
    m_.write(kStatus, uint8_t(status | 0x0F));
    act(17, Act::CodeDone);
}

void Monitor::code_done() {
    // what the ROM leaves in the registers
    const uint8_t last = m_.read(0xFFFF);
    const bool high = line();
    m_.cpu.a = last;
    m_.cpu.ccr = uint8_t(ccr::kOnes | ccr::kI | (high ? ccr::kC : 0) | (last == 0 ? ccr::kZ : 0) |
                         ((last & 0x80) != 0 ? ccr::kN : 0));
    if (!high) {
        m_.cpu.pc = kRamProgram;
        act(2, Act::Run);
        return;
    }
    // It ends in an SWI, so the host finds the registers on the stack as after any other.
    push(uint8_t(kSwiEntry & 0xFF));
    push(uint8_t(kSwiEntry >> 8));
    push(m_.cpu.x());
    push(m_.cpu.a);
    push(m_.cpu.ccr);
    push(m_.cpu.h());
    drive(false);
    send_break(9 + 15);
}

// --------------------------------------------------------------------------------------------------- the commands

void Monitor::received(bool ok) {
    switch (want_) {
        case Want::Code:
        case Want::RestOfCode: {
            if (!ok) {
                send_break(12);
                return;
            }
            const bool matches = want_ == Want::Code && m_.mem.bytes[m_.cpu.hx] == byte_;
            if (byte_ == 0) {
                m_.write(kStatus, uint8_t(m_.read(kStatus) - 1));
                after(4);
            }
            m_.cpu.hx = uint16_t(m_.cpu.hx + 1);
            after(12);
            next_code_byte(matches);
            return;
        }
        case Want::Opcode:
            if (!ok) {
                send_break(7);
                return;
            }
            opcode_ = byte_ | 0x08;
            if ((opcode_ & 0x40) != 0) {
                receive(15, Want::AddressHigh);
            } else {
                decode(11);
            }
            return;
        case Want::AddressHigh:
        case Want::AddressLow:
            if (!ok) {
                // The ROM takes two bytes more off the stack than it has put there.
                m_.cpu.sp = uint16_t(m_.cpu.sp + 2);
                send_break(5);
            } else if (want_ == Want::AddressHigh) {
                m_.cpu.set_h(byte_);
                receive(11, Want::AddressLow);
            } else {
                m_.cpu.set_x(byte_);
                decode(4);
            }
            return;
        case Want::Data:
            if (ok) {
                wait_for_cancel(7);
            } else {
                send_break(7);
            }
            return;
    }
}

// The opcode's bits say what to do, so many that are not in the data sheet do something: $40 an address follows,
// $01 a write, $10 the next address, $02 a read, $04 the stack pointer.
void Monitor::decode(uint32_t cycles) {
    if ((opcode_ & 0x01) != 0) {
        receive(cycles + 14, Want::Data);
    } else {
        wait_for_cancel(cycles + 11);
    }
}

void Monitor::execute() {
    hc08::CpuState& cpu = m_.cpu;
    const bool next = (opcode_ & 0x10) != 0;
    if ((opcode_ & 0x01) != 0) {  // WRITE, IWRITE
        cpu.hx = uint16_t(cpu.hx + (next ? 1 : 0));
        act(next ? 7 : 2, Act::Store);
    } else if (next) {  // IREAD: two bytes
        act(8, Act::LoadFirst);
    } else if ((opcode_ & 0x02) != 0) {  // READ
        act(10, Act::Load);
    } else if ((opcode_ & 0x04) != 0) {  // READSP
        cpu.hx = uint16_t(cpu.sp + 1);
        send(21, cpu.h(), Sent::StackHigh);
    } else if (opcode_ == 0x28) {  // RUN: PULH and RTI
        cpu.set_h(pull());
        cpu.ccr = uint8_t(pull() | ccr::kOnes);
        cpu.a = pull();
        cpu.set_x(pull());
        const uint8_t high = pull();
        cpu.pc = uint16_t((uint16_t(high) << 8) | pull());
        act(25, Act::Run);
    } else {
        send_break(20);
    }
}

void Monitor::do_act() {
    hc08::CpuState& cpu = m_.cpu;
    switch (act_) {
        case Act::CodeDone:
            code_done();
            return;
        case Act::Load:
            send(4, m_.read(cpu.hx), Sent::Last);
            return;
        case Act::LoadFirst:
            cpu.hx = uint16_t(cpu.hx + 1);
            send(4, m_.read(cpu.hx), Sent::FirstOfTwo);
            return;
        case Act::LoadSecond:
            cpu.hx = uint16_t(cpu.hx + 1);
            send(4, m_.read(cpu.hx), Sent::Last);
            return;
        case Act::Store:
            m_.write(cpu.hx, byte_);
            receive(7, Want::Opcode);
            return;
        case Act::Run:
            phase_ = Phase::Off;
            m_.release();
            return;
    }
}

void Monitor::save(std::vector<uint8_t>& out) const {
    common::put_value(out, test_voltage_);
    common::put_value(out, entry_);
    common::put_value(out, unlocked_);
    common::put_value(out, phase_);
    common::put_value(out, at_);
    common::put_value(out, want_);
    common::put_value(out, sampling_);
    common::put_value(out, then_);
    common::put_value(out, act_);
    common::put_value(out, samples_);
    common::put_value(out, highs_);
    common::put_value(out, bit_);
    common::put_value(out, byte_);
    common::put_value(out, opcode_);
}

void Monitor::load(const uint8_t*& in) {
    common::get_value(in, test_voltage_);
    common::get_value(in, entry_);
    common::get_value(in, unlocked_);
    common::get_value(in, phase_);
    common::get_value(in, at_);
    common::get_value(in, want_);
    common::get_value(in, sampling_);
    common::get_value(in, then_);
    common::get_value(in, act_);
    common::get_value(in, samples_);
    common::get_value(in, highs_);
    common::get_value(in, bit_);
    common::get_value(in, byte_);
    common::get_value(in, opcode_);
    apply();
}

}  // namespace sim::gz60
