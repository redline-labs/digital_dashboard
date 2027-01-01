#include "sc560002/sci.h"

#include <algorithm>
#include <bit>
#include <utility>

#include <spdlog/spdlog.h>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "mcore/machine.h"

namespace sim::sc560002 {

using common::get_value;
using common::KLine;
using common::LineFrame;
using common::Party;
using common::put_value;
using common::UartRx;
namespace bus_note = mcore::bus_note;

namespace {

constexpr uint32_t kRegisterBytes = 16;
constexpr uint32_t kFirstStoredByte = 8;
constexpr uint32_t kClocksPerBaudCount = 16;

namespace cr1 {
constexpr uint8_t kLoops = 0x80;
constexpr uint8_t kReceiverSource = 0x20;  // with LOOPS: the TXD pin instead of the transmitter's output
constexpr uint8_t kNineBits = 0x10;
constexpr uint8_t kAddressMarkWakes = 0x08;  // and an idle line does not
constexpr uint8_t kIdleAfterStop = 0x04;
constexpr uint8_t kParityEnable = 0x02;
constexpr uint8_t kParityOdd = 0x01;
}  // namespace cr1

namespace cr2 {
constexpr uint8_t kReceiveInterrupt = 0x20;
constexpr uint8_t kOtherInterrupts = 0xD0;  // TIE, TCIE, ILIE
constexpr uint8_t kTransmitterEnable = 0x08;
constexpr uint8_t kReceiverEnable = 0x04;
constexpr uint8_t kReceiverAsleep = 0x02;
constexpr uint8_t kSendBreak = 0x01;
}  // namespace cr2

namespace sr1 {
constexpr uint8_t kDataEmpty = 0x80;
constexpr uint8_t kComplete = 0x40;
constexpr uint8_t kDataFull = 0x20;
constexpr uint8_t kIdle = 0x10;
constexpr uint8_t kOverrun = 0x08;
constexpr uint8_t kNoise = 0x04;
constexpr uint8_t kFramingError = 0x02;
constexpr uint8_t kParityError = 0x01;
constexpr uint8_t kTransmitFlags = kDataEmpty | kComplete;
constexpr uint8_t kReceiveFlags = uint8_t(~kTransmitFlags);
}  // namespace sr1

constexpr uint8_t kReceiveBit8 = 0x80;
constexpr uint8_t kTransmitBit8 = 0x40;
constexpr uint16_t kDataBit8 = 0x100;
constexpr uint8_t kRxdPin = 0x01;

// A receiver looks back one character at most, which takes 11 bits of the slowest divisor, 180 ms at 8 MHz. The line
// forgets what is older than this fraction of a second.
constexpr uint64_t kHistoryPerSecond = 4;

// The one of the stored bytes that is known to be storage; the others drive pins on similar parts.
constexpr uint32_t kPlainByte = 0xA;

model_gap::Once<8> interrupt_of_unknown_source;
model_gap::Once<16> stored_register_write;

constexpr uint16_t low_bits(unsigned count) {
    return uint16_t((1u << count) - 1);
}

bool has_odd_ones(uint16_t data) {
    return (std::popcount(data) & 1) != 0;
}

}  // namespace

Sci::Sci(std::shared_ptr<KLine> line)
    : mcore::Device("sci", common::Timing::Timed), line_(std::move(line)) {
    line_->listen([this] { replan(); });
    loop_.listen([this] { replan(); });
    reset();
}

void Sci::reset() {
    const uint64_t now = state_.now;
    state_ = State{};
    state_.now = now;
    regs_ = Registers{};
    receiver_ = UartRx{};
    receiver_.hunt_from = now;  // the line forgets what is older
    next_event_ = kNever;
}

bool Sci::nine_bits() const {
    return (regs_.control1 & cr1::kNineBits) != 0;
}
bool Sci::looped() const {
    return (regs_.control1 & cr1::kLoops) != 0;
}
bool Sci::parity_enabled() const {
    return (regs_.control1 & cr1::kParityEnable) != 0;
}
bool Sci::wakes_at_address_mark() const {
    return (regs_.control1 & cr1::kAddressMarkWakes) != 0;
}
bool Sci::transmitter_on() const {
    return (regs_.control2 & cr2::kTransmitterEnable) != 0;
}
bool Sci::receiver_on() const {
    return (regs_.control2 & cr2::kReceiverEnable) != 0;
}
bool Sci::receiver_asleep() const {
    return (regs_.control2 & cr2::kReceiverAsleep) != 0;
}
bool Sci::sends_break() const {
    return (regs_.control2 & cr2::kSendBreak) != 0;
}

uint32_t Sci::bit_ticks() const {
    const uint64_t ticks_per_clock = machine_ ? machine_->ticks_per_core_cycle() : 1;
    return uint32_t(kClocksPerBaudCount * divisor() * ticks_per_clock);
}

uint64_t Sci::character_ticks() const {
    return uint64_t(bit_ticks()) * frame_bits();
}

uint64_t Sci::time_now() const {
    return machine_ ? machine_->now() : 0;
}

void Sci::update() {
    const bool received = (state_.flags & (sr1::kDataFull | sr1::kOverrun)) != 0;
    irq_.set(received && (regs_.control2 & cr2::kReceiveInterrupt) != 0, time_now());
    next_event_ = std::min({state_.shift_end, receiver_.completion(), state_.idle_at, state_.wake_at});
}

void Sci::replan() {
    receiver_.enabled = receiver_on() && divisor() != 0;
    receiver_.plan(receiver_input(), state_.now, bit_ticks(), frame_bits());
    update();
}

void Sci::core_clock_changed(uint64_t) {
    replan();
    if (transmitter_on() || receiver_on()) {
        log_baud();
    }
}

// ---- transmitter

// The next thing to send, if there is one: a break goes before the preamble, and that before data.
void Sci::start_transmitter(uint64_t at) {
    const uint32_t bit = bit_ticks();
    if (bit == 0) {
        return;
    }
    if (sends_break()) {
        LineFrame zeros;
        zeros.start = at;
        zeros.bit = bit;
        zeros.nbits = frame_bits();
        state_.sending_break = true;
        state_.flags &= uint8_t(~sr1::kComplete);
        state_.shift_end = zeros.end();
        send(zeros);
        return;
    }
    if (state_.preamble_due) {
        state_.preamble_due = false;
        state_.flags &= uint8_t(~sr1::kComplete);
        state_.shift_end = at + character_ticks();
        return;
    }
    if (state_.flags & sr1::kDataEmpty) {
        return;
    }
    const LineFrame character = LineFrame::uart_character(at, bit, data_to_send(), nine_bits() ? 9 : 8);
    state_.flags = uint8_t((state_.flags | sr1::kDataEmpty) & ~sr1::kComplete);
    state_.shift_end = character.end();
    tx_chars++;
    send(character);
}

// The data register, with the parity in place of its last bit if that is on.
uint16_t Sci::data_to_send() const {
    const unsigned data_bits = nine_bits() ? 9 : 8;
    if (!parity_enabled()) {
        return state_.transmit_data & low_bits(data_bits);
    }
    const uint16_t others = state_.transmit_data & low_bits(data_bits - 1);
    const bool odd = (regs_.control1 & cr1::kParityOdd) != 0;
    return uint16_t(others | (uint32_t(has_odd_ones(others) != odd) << (data_bits - 1)));
}

// In a loop mode too the transmitter drives the line.
void Sci::send(const LineFrame& character) {
    if (looped()) {
        loop_.drive(Party::Ecu, character);
    }
    line_->drive(Party::Ecu, character);
}

void Sci::transmitter_done(uint64_t at) {
    state_.shift_end = kNever;
    if (state_.sending_break) {
        if (transmitter_on() && sends_break()) {
            start_transmitter(at);
        } else {
            state_.sending_break = false;
            state_.shift_end = at + bit_ticks();  // a 1, so that the next start bit is seen
        }
        return;
    }
    const bool more = state_.preamble_due || !(state_.flags & sr1::kDataEmpty) || sends_break();
    if (transmitter_on() && more) {
        start_transmitter(at);
    } else {
        state_.flags |= sr1::kComplete;
    }
}

// ---- receiver

const KLine& Sci::receiver_input() const {
    return looped() ? loop_ : *line_;
}

void Sci::hunt_from_now() {
    receiver_.start = kNever;
    receiver_.hunt_from = state_.now;
}

void Sci::count_idle_from(uint64_t from) {
    state_.idle_from = from;
    state_.idle_at = from + character_ticks();
    state_.wake_at = receiver_asleep() && !wakes_at_address_mark() ? state_.idle_at : kNever;
}

void Sci::wake_receiver() {
    regs_.control2 &= uint8_t(~cr2::kReceiverAsleep);
}

// A whole character has been sampled.
void Sci::receiver_done() {
    const uint64_t started = receiver_.start;
    const uint64_t completed = receiver_.completion();
    const uint64_t bit = receiver_.bit;
    const unsigned data_bits = receiver_.nbits - 2u;
    const UartRx::Char character = receiver_.take(receiver_input());
    if (character.valid) {
        rx_chars++;
        const bool address_mark = ((character.data >> (data_bits - 1)) & 1) != 0;
        if (wakes_at_address_mark() && address_mark) {
            wake_receiver();
        }
        if (!receiver_asleep()) {
            latch(character, data_bits);
        }

        // The idle count starts at the stop bit's sample point or, with ILT clear, where the last 0 bit before it ends.
        if ((regs_.control1 & cr1::kIdleAfterStop) || character.fe) {
            count_idle_from(completed);
        } else {
            const unsigned zeros = unsigned(~character.data) & low_bits(data_bits);
            count_idle_from(started + bit * (unsigned(std::bit_width(zeros)) + 1));
        }
    }
    receiver_.plan(receiver_input(), state_.now, bit_ticks(), frame_bits());
}

// A character that comes before the last one and its errors are cleared is lost.
void Sci::latch(const UartRx::Char& character, unsigned data_bits) {
    if (state_.flags & sr1::kDataFull) {
        state_.flags |= sr1::kOverrun;
        rx_errors++;
        return;
    }
    const bool odd = (regs_.control1 & cr1::kParityOdd) != 0;
    const bool parity_error = parity_enabled() && has_odd_ones(character.data & low_bits(data_bits)) != odd;
    uint8_t errors = character.fe ? sr1::kFramingError : uint8_t(0);
    errors |= character.nf ? sr1::kNoise : uint8_t(0);
    errors |= parity_error ? sr1::kParityError : uint8_t(0);
    constexpr uint8_t kErrors = sr1::kFramingError | sr1::kNoise | sr1::kParityError;
    state_.flags = uint8_t((state_.flags & ~kErrors) | errors | sr1::kDataFull);
    state_.receive_data = character.data & low_bits(nine_bits() ? 9 : 8);
    state_.idle_armed = true;
    rx_errors += errors ? 1 : 0;
}

// ---- time

void Sci::sync(uint64_t now) {
    now = std::max(now, state_.now);
    for (;;) {
        const uint64_t received = receiver_.completion();
        const uint64_t event = std::min({state_.shift_end, received, state_.wake_at, state_.idle_at});
        if (event > now) {
            break;
        }
        state_.now = event;
        const bool line_quiet = receiver_.start == kNever || receiver_.start >= event;

        // of those due together, in this order
        if (event == state_.shift_end) {
            transmitter_done(event);
        } else if (event == received) {
            receiver_done();
        } else if (event == state_.wake_at) {
            state_.wake_at = kNever;
            if (line_quiet && receiver_asleep() && !wakes_at_address_mark()) {
                wake_receiver();  // the idle character that wakes it sets no flag
                state_.idle_at = kNever;
                state_.idle_armed = false;
            }
        } else {
            state_.idle_at = kNever;
            if (state_.idle_armed && line_quiet && !receiver_asleep()) {
                state_.flags |= sr1::kIdle;
                state_.idle_armed = false;
            }
        }
    }
    state_.now = now;
    const uint64_t history = machine_ ? machine_->hz() / kHistoryPerSecond : kNever;
    if (now > history) {
        line_->prune(now - history);
    }
    update();
}

// ---- registers

uint32_t Sci::read(uint32_t offset, unsigned size) {
    uint32_t value = 0;
    for (unsigned i = 0; i < size; i++) {
        value = (value << 8) | read_byte(offset + i);
    }
    update();
    return value;
}

void Sci::write(uint32_t offset, unsigned size, uint32_t value) {
    for (unsigned i = 0; i < size; i++) {
        write_byte(offset + i, uint8_t(value >> (8 * (size - 1 - i))));
    }
}

uint8_t Sci::read_byte(uint32_t offset) {
    if (offset >= kRegisterBytes) {
        bus_note::beyond_registers();
        return 0;
    }
    switch (Reg(offset)) {
        case Reg::BaudHigh: return regs_.baud_high;
        case Reg::BaudLow: return regs_.baud_low;
        case Reg::Control1: return regs_.control1;
        case Reg::Control2: return regs_.control2;
        case Reg::Status1: return state_.flags_seen = state_.flags;
        case Reg::Status2: {
            const bool receiving = receiver_.start != kNever && receiver_.start <= state_.now;
            return receiving || state_.idle_at != kNever ? 1 : 0;  // active until the line is idle
        }
        case Reg::DataHigh: {
            const uint8_t bit8 = (state_.receive_data & kDataBit8) ? kReceiveBit8 : uint8_t(0);
            return bit8 | regs_.transmit_bit8;
        }
        case Reg::DataLow: return read_data_low();
        case Reg::Port: {
            const uint8_t stored = regs_.bytes_from_8[offset - kFirstStoredByte];
            return uint8_t((stored & ~kRxdPin) | (line_->level(state_.now, Party::Ecu) ? kRxdPin : 0));
        }
    }
    return regs_.bytes_from_8[offset - kFirstStoredByte];
}

uint8_t Sci::read_data_low() {
    state_.flags &= uint8_t(~(state_.flags_seen & sr1::kReceiveFlags));
    state_.flags_seen &= sr1::kTransmitFlags;
    return uint8_t(state_.receive_data);
}

void Sci::write_byte(uint32_t offset, uint8_t value) {
    if (offset >= kRegisterBytes) {
        bus_note::beyond_registers();
        return;
    }
    switch (Reg(offset)) {
        case Reg::BaudHigh:
            regs_.baud_high = value;
            replan();
            return;
        case Reg::BaudLow:
            regs_.baud_low = value;
            log_baud();
            replan();
            return;
        case Reg::Control1: write_control1(value); return;
        case Reg::Control2: write_control2(value); return;
        case Reg::Status1:
        case Reg::Status2: return;  // read only
        case Reg::DataHigh:
            regs_.transmit_bit8 = value & kTransmitBit8;
            state_.transmit_data = uint16_t((state_.transmit_data & 0xFF) | (regs_.transmit_bit8 ? kDataBit8 : 0));
            return;
        case Reg::DataLow: write_data_low(value); return;
        case Reg::Port: break;
    }
    if (offset != kPlainByte) {
        model_gap::warn(stored_register_write, offset,
                        "sci: write 0x{:02X} to register +0x{:X}, known, not modelled (port and data-direction bits "
                        "that drive the K-line pin)",
                        value, offset);
    }
    regs_.bytes_from_8[offset - kFirstStoredByte] = value;
}

void Sci::write_control1(uint8_t value) {
    const uint8_t changed = regs_.control1 ^ value;
    regs_.control1 = value;
    if (changed & (cr1::kLoops | cr1::kReceiverSource)) {
        hunt_from_now();  // on the new input
        if (looped()) {
            SPDLOG_ERROR(
                "sci: {} mode (SCICR1 0x{:02X}) at {:.6f} s: the transmitter drives the K-line as in normal mode "
                "(ambiguous: what drives the TXD pin in a loop mode of this chip is not known)",
                (value & cr1::kReceiverSource) ? "single-wire" : "loop", value, machine_ ? machine_->seconds() : 0.0);
        }
    }
    replan();
}

void Sci::write_control2(uint8_t value) {
    const uint8_t turned_on = value & uint8_t(~regs_.control2);
    regs_.control2 = value;
    for (unsigned bits = value & cr2::kOtherInterrupts; bits != 0; bits &= bits - 1) {
        const unsigned bit = unsigned(std::countr_zero(bits));
        model_gap::warn(interrupt_of_unknown_source, bit,
                        "sci: SCICR2 interrupt enable whose INTC source is unknown (no request is raised): bit {} set "
                        "(register value 0x{:02X})",
                        bit, value);
    }

    if (turned_on & cr2::kTransmitterEnable) {
        state_.preamble_due = true;
        state_.flags &= uint8_t(~sr1::kComplete);
        if (transmitter_idle()) {
            start_transmitter(state_.now);
        }
    }

    if (turned_on & cr2::kReceiverEnable) {
        hunt_from_now();
        state_.idle_from = state_.now;
    }

    if ((turned_on & cr2::kReceiverAsleep) && !wakes_at_address_mark()) {
        // The idle count that runs already decides. On a line that is idle the receiver wakes within a bit: measured
        // on a unit, 82 to 85 us at a bit of 96.2 us.
        const uint64_t at_once = state_.now + uint64_t(bit_ticks()) * 7 / 8;
        state_.wake_at = std::max(state_.idle_from + character_ticks(), at_once);
    }
    if (!receiver_asleep()) {
        state_.wake_at = kNever;
    }

    if ((turned_on & cr2::kSendBreak) && transmitter_on() && transmitter_idle()) {
        start_transmitter(state_.now);
    }
    replan();
}

void Sci::write_data_low(uint8_t value) {
    state_.transmit_data = uint16_t((state_.transmit_data & kDataBit8) | value);
    state_.flags &= uint8_t(~(state_.flags_seen & sr1::kTransmitFlags));
    state_.flags_seen &= sr1::kReceiveFlags;
    if (transmitter_on() && transmitter_idle()) {
        start_transmitter(state_.now);
    }
    update();
}

// The rate, once for each divisor and clock.
void Sci::log_baud() {
    if (divisor() == 0 || !machine_ || (divisor() == logged_divisor_ && machine_->core_hz() == logged_clock_hz_)) {
        return;
    }
    logged_divisor_ = divisor();
    logged_clock_hz_ = machine_->core_hz();
    SPDLOG_INFO("sci: SBR {}: {:.0f} baud at f_sys {:.3f} MHz", logged_divisor_,
                double(logged_clock_hz_) / (kClocksPerBaudCount * logged_divisor_), double(logged_clock_hz_) / 1e6);
}

// ---- snapshots

void Sci::save(std::vector<uint8_t>& out) const {
    put_value(out, state_);
    put_value(out, receiver_);
    put_value(out, regs_);
    put_value(out, next_event_);
    put_value(out, tx_chars);
    put_value(out, rx_chars);
    put_value(out, rx_errors);
    line_->save(out);
    loop_.save(out);
}

void Sci::load(const uint8_t*& in) {
    get_value(in, state_);
    get_value(in, receiver_);
    get_value(in, regs_);
    get_value(in, next_event_);
    get_value(in, tx_chars);
    get_value(in, rx_chars);
    get_value(in, rx_errors);
    line_->load(in);
    loop_.load(in);
}

}  // namespace sim::sc560002
