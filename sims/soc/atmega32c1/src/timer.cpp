#include "atmega32c1/timer.h"

#include <algorithm>

#include "atmega32c1/registers.h"
#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::atmega32c1 {

const TimerLayout kTimer0{"timer0",    false,       reg::TCCR0A, reg::TCCR0B,          reg::TCNT0,
                          reg::OCR0A,  reg::OCR0B,  0,           reg::TIMSK0,          reg::TIFR0,
                          vector::kT0Overflow, vector::kT0CompareA, vector::kT0CompareB};
const TimerLayout kTimer1{"timer1",    true,        reg::TCCR1A, reg::TCCR1B,          reg::TCNT1L,
                          reg::OCR1AL, reg::OCR1BL, reg::ICR1L,  reg::TIMSK1,          reg::TIFR1,
                          vector::kT1Overflow, vector::kT1CompareA, vector::kT1CompareB};

namespace {
constexpr uint8_t kTov = 0x01, kOcfA = 0x02, kOcfB = 0x04;
constexpr uint8_t kFlags = kTov | kOcfA | kOcfB;

sim::model_gap::Once<16> clock_gap;
sim::model_gap::Once<32> mode_gap;
}  // namespace

Timer::Timer(const TimerLayout& layout)
    : Device(std::string(layout.name), common::Timing::Timed), at_(layout) {
}

void Timer::attach(avr::Machine& machine) {
    Device::attach(machine);
    using avr::Access;
    const auto registers = [&](uint16_t low, Access on_read, Access on_write) {
        machine.claim(low, *this, on_read, on_write);
        if (at_.wide) {
            machine.claim(uint16_t(low + 1), *this, on_read, on_write);
        }
    };
    machine.claim(at_.tccra, *this, Access::Plain, Access::Device);
    machine.claim(at_.tccrb, *this, Access::Plain, Access::Device);
    registers(at_.tcnt, Access::Device, Access::Device);
    registers(at_.ocra, Access::Plain, Access::Device);
    registers(at_.ocrb, Access::Plain, Access::Device);
    if (at_.icr != 0) {
        registers(at_.icr, Access::Plain, Access::Device);
    }
    // an interrupt's mask is often written to what it was, or while its flag is down: update_lines() keeps the gate
    machine.claim(at_.timsk, *this, Access::Plain, Access::Gated);
    machine.claim(at_.tifr, *this, Access::Device, Access::Device);
    machine.claim_vector(at_.overflow, *this);
    machine.claim_vector(at_.compare_a, *this);
    machine.claim_vector(at_.compare_b, *this);
}

uint32_t Timer::value(uint16_t low) const {
    return at_.wide ? uint32_t(reg16(low)) : uint32_t(reg(low));
}

uint32_t Timer::prescale() const {
    static constexpr uint16_t kDivide[8] = {0, 1, 8, 64, 256, 1024, 0, 0};
    return kDivide[reg(at_.tccrb) & 7];
}

Timer::Mode Timer::mode() const {
    const uint8_t a = reg(at_.tccra);
    const uint8_t b = reg(at_.tccrb);
    if (!at_.wide) {
        const uint32_t ocra = value(at_.ocra);
        switch (((b >> 1) & 4) | (a & 3)) {
            case 0: return {0xFF, false, false, false};
            case 1: return {0xFF, true, true, false};
            case 2: return {ocra, false, false, false};
            case 3: return {0xFF, false, true, true};
            case 5: return {ocra, true, true, false};
            case 7: return {ocra, false, true, true};
            default: break;
        }
    } else {
        const unsigned wgm = ((b >> 1) & 0xCu) | (a & 3u);
        static constexpr uint32_t kFixed[4] = {0xFFFF, 0x00FF, 0x01FF, 0x03FF};
        switch (wgm) {
            case 0: return {0xFFFF, false, false, false};
            case 1: case 2: case 3: return {kFixed[wgm], true, true, false};
            case 4: return {value(at_.ocra), false, false, false};
            case 5: case 6: case 7: return {kFixed[wgm - 4], false, true, true};
            case 8: case 10: return {value(at_.icr), true, true, false};
            case 9: case 11: return {value(at_.ocra), true, true, false};
            case 12: return {value(at_.icr), false, false, false};
            case 14: return {value(at_.icr), false, true, true};
            case 15: return {value(at_.ocra), false, true, true};
            default: break;
        }
    }
    sim::model_gap::warn(mode_gap, size_t(at_.wide) * 16 + (a & 3u), "{}: a reserved waveform mode, counting as normal",
                         at_.name);
    return {largest(), false, false, false};
}

// The counter changes direction or wraps, and flags go up one clock after it equals a compare value: between those it
// only counts.
uint32_t Timer::to_boundary(const Mode& mode) const {
    if (mode.phase_correct) {
        if (mode.top == 0) {
            return 1;
        }
        uint32_t nearest = down_ ? count_ : (count_ < mode.top ? mode.top - count_ : 1);
        for (const uint16_t at : {at_.ocra, at_.ocrb}) {
            const uint32_t match = value(at);
            if (down_ ? count_ >= match : count_ <= match) {
                nearest = std::min(nearest, (down_ ? count_ - match : match - count_) + 1);
            }
        }
        return std::max(nearest, 1u);
    }
    // up to the top, or past it (it was lowered) to the largest count
    uint32_t nearest = (count_ <= mode.top ? mode.top : largest()) - count_ + 1;
    for (const uint16_t at : {at_.ocra, at_.ocrb}) {
        const uint32_t match = value(at);
        if (count_ <= match) {
            nearest = std::min(nearest, match - count_ + 1);
        }
    }
    return nearest;
}

void Timer::step(uint32_t ticks, const Mode& mode, uint8_t& flags) {
    if (mode.phase_correct) {
        const uint32_t before = count_;
        const bool was_down = down_;
        if (mode.top == 0) {
            count_ = 0;
            flags |= kTov;
        } else if (!down_) {
            count_ += ticks;
            if (count_ >= mode.top) {
                count_ = mode.top;
                down_ = true;
            }
        } else {
            count_ -= std::min(ticks, count_);
            if (count_ == 0) {
                down_ = false;
                flags |= kTov;
            }
        }
        const auto matched = [&](uint32_t match) {
            return was_down ? before >= match && before - match + 1 == ticks : before <= match && match - before + 1 == ticks;
        };
        flags |= matched(value(at_.ocra)) ? kOcfA : uint8_t{0};
        flags |= matched(value(at_.ocrb)) ? kOcfB : uint8_t{0};
        return;
    }
    const uint32_t last = count_ + ticks - 1;
    flags |= last == value(at_.ocra) ? kOcfA : uint8_t{0};
    flags |= last == value(at_.ocrb) ? kOcfB : uint8_t{0};
    if (last == mode.top || last == largest()) {
        if (last == largest() || mode.overflow_at_top) {
            flags |= kTov;
        }
        count_ = 0;
    } else {
        count_ = last + 1;
    }
}

void Timer::advance(uint64_t now) {
    const uint32_t divide = prescale();
    if (divide != 0 && now > synced_) {
        uint64_t ticks = (now - epoch_) / divide - (synced_ - epoch_) / divide;
        const Mode how = mode();
        uint8_t& flags = reg(at_.tifr);
        const uint64_t period = how.phase_correct ? 2ull * std::max(how.top, 1u) : uint64_t(how.top) + 1;
        bool been_around = false;
        while (ticks != 0) {
            const auto n = uint32_t(std::min<uint64_t>(ticks, to_boundary(how)));
            step(n, how, flags);
            ticks -= n;
            if (count_ == 0 && !down_) {
                // nobody looked for a while: one whole period raises every flag there is, and more change nothing
                if (been_around) {
                    ticks %= period;
                }
                been_around = true;
            }
        }
    }
    synced_ = now;
}

void Timer::plan() {
    event_ = kNever;
    const uint32_t divide = prescale();
    // a flag that is up already as well: leaving it out would end the CPU's quantum when the interrupt is taken and
    // the event comes back
    const uint8_t watch = wanted_;
    if (divide == 0 || watch == 0) {
        return;
    }
    // Walk ahead on a copy until a watched flag would go up. A period holds a handful of boundaries.
    const Mode how = mode();
    const uint32_t count = count_;
    const bool down = down_;
    uint64_t ticks = 0;
    uint8_t flags = 0;
    for (int k = 0; k < 16 && (flags & watch) == 0; k++) {
        const uint32_t n = to_boundary(how);
        step(n, how, flags);
        ticks += n;
    }
    count_ = count;
    down_ = down;
    if (flags & watch) {
        event_ = epoch_ + ((synced_ - epoch_) / divide + ticks) * divide;
    }
}

void Timer::update_lines() {
    const uint8_t flags = reg(at_.tifr);
    const uint8_t up = uint8_t(flags & reg(at_.timsk));
    m().set_line(at_.overflow, (up & kTov) != 0);
    m().set_line(at_.compare_a, (up & kOcfA) != 0);
    m().set_line(at_.compare_b, (up & kOcfB) != 0);
    // a mask bit matters now if its flag is up, or if its flag has no event planned yet
    m().core().write_gate[at_.timsk] = uint8_t(flags | (~wanted_ & kFlags));
}

void Timer::sync(uint64_t now) {
    advance(now);
    plan();
    update_lines();
}

void Timer::reset() {
    epoch_ = m().now();
    synced_ = epoch_;
    count_ = 0;
    down_ = false;
    wanted_ = 0;
    temp_ = 0;
    event_ = kNever;
    update_lines();
}

uint8_t Timer::peek(uint16_t address) {
    if (address == at_.tcnt) {
        return uint8_t(count_);
    }
    if (at_.wide && address == at_.tcnt + 1) {
        return uint8_t(count_ >> 8);
    }
    return reg(address);
}

uint8_t Timer::read(uint16_t address) {
    if (at_.wide && address == at_.tcnt) {
        temp_ = uint8_t(count_ >> 8);
        return uint8_t(count_);
    }
    if (at_.wide && address == at_.tcnt + 1) {
        return temp_;
    }
    return peek(address);
}

void Timer::write(uint16_t address, uint8_t value) {
    if (address == at_.tifr) {
        reg(address) = uint8_t(reg(address) & ~value);  // a one clears its flag
    } else if (address == at_.timsk) {
        reg(address) = value;
        wanted_ |= uint8_t(value & kFlags);
    } else if (address == at_.tccra || address == at_.tccrb) {
        if (address == at_.tccrb && (value & 7) >= 6) {
            sim::model_gap::warn(clock_gap, size_t(at_.wide), "{}: clocked from its pin; it stands still", at_.name);
        }
        reg(address) = value;
        if (count_ > largest() || !mode().phase_correct) {
            down_ = false;
        }
    } else if (at_.wide && ((address ^ at_.tcnt) & 1) != 0) {
        temp_ = value;  // the high byte waits for the low one
    } else {
        if (address == at_.tcnt) {
            count_ = at_.wide ? uint32_t(value | (temp_ << 8)) : value;
        } else if (at_.wide) {
            set_reg16(address, uint16_t(value | (temp_ << 8)));
        } else {
            reg(address) = value;
        }
    }
    plan();
    update_lines();
}

void Timer::write_bit(uint16_t address, uint8_t bit, bool set) {
    const auto mask = uint8_t(1u << bit);
    if (address == at_.tifr) {
        write(address, set ? mask : uint8_t{0});  // the other flags stay
        return;
    }
    const uint8_t old = reg(address);
    write(address, uint8_t(set ? old | mask : old & ~mask));
}

void Timer::acknowledge(unsigned taken) {
    const uint8_t flag = taken == at_.overflow ? kTov : taken == at_.compare_a ? kOcfA : kOcfB;
    reg(at_.tifr) = uint8_t(reg(at_.tifr) & ~flag);
    update_lines();
}

std::optional<double> Timer::high_fraction(Output output) const {
    const unsigned com = (reg(at_.tccra) >> (output == Output::A ? 6 : 4)) & 3u;
    const Mode how = mode();
    if (com < 2 || !how.pwm) {
        return std::nullopt;
    }
    const uint32_t compare = std::min(value(output == Output::A ? at_.ocra : at_.ocrb), how.top);
    // Phase correct, the output is up for 2 * compare of 2 * top clocks; fast, for compare + 1 of top + 1, or never
    // quite off (the data sheet's narrow spike at 0).
    const double up = how.phase_correct ? (how.top == 0 ? 0.0 : double(compare) / double(how.top))
                                        : double(compare + 1) / double(how.top + 1);
    return com == 2 ? up : 1.0 - up;
}

void Timer::save(std::vector<uint8_t>& out) const {
    for (const uint64_t v : {epoch_, synced_, event_}) {
        common::put_value(out, v);
    }
    common::put_value(out, count_);
    common::put_value(out, down_);
    common::put_value(out, wanted_);
    common::put_value(out, temp_);
}

void Timer::load(const uint8_t*& in) {
    common::get_value(in, epoch_);
    common::get_value(in, synced_);
    common::get_value(in, event_);
    common::get_value(in, count_);
    common::get_value(in, down_);
    common::get_value(in, wanted_);
    common::get_value(in, temp_);
    update_lines();
}

}  // namespace sim::atmega32c1
