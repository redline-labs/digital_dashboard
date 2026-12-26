// Timer/Counter 0 (8 bits) and 1 (16 bits): the prescaler, the counting modes, the compare and overflow flags with their
// interrupts, and the duty of the compare outputs, which is what a board does with a PWM pin.
//
// The counter is a function of time, worked out when somebody looks and at the flags' events. Not modelled: the double
// buffering of OCR in the PWM modes (a new value counts at once), input capture, external clocks, FOC, and the level of a
// compare output from one cycle to the next.
#pragma once

#include <array>
#include <string>

#include "atmega32c1/registers.h"
#include "avr/machine.h"

namespace sim::atmega32c1 {

// Where one of the two timers' registers and vectors are.
struct TimerLayout {
    std::string_view name;
    bool wide;  // 16 bits: two-byte registers through TEMP
    uint16_t tccra, tccrb, tcnt, ocra, ocrb, icr, timsk, tifr;
    unsigned overflow, compare_a, compare_b;
};
inline constexpr TimerLayout kTimer0{"timer0",    false,       reg::TCCR0A, reg::TCCR0B,          reg::TCNT0,
                                     reg::OCR0A,  reg::OCR0B,  0,           reg::TIMSK0,          reg::TIFR0,
                                     vector::kT0Overflow, vector::kT0CompareA, vector::kT0CompareB};
inline constexpr TimerLayout kTimer1{"timer1",    true,        reg::TCCR1A, reg::TCCR1B,          reg::TCNT1L,
                                     reg::OCR1AL, reg::OCR1BL, reg::ICR1L,  reg::TIMSK1,          reg::TIFR1,
                                     vector::kT1Overflow, vector::kT1CompareA, vector::kT1CompareB};

class Timer final : public avr::Device {
   public:
    explicit Timer(const TimerLayout& layout);

    // How a compare output spends its time: the part of a period it is high, or nullopt while the pin is the port's.
    enum class Output : uint8_t { A, B };
    std::optional<double> high_fraction(Output output) const;

    uint64_t next_event() const override {
        return event_;
    }
    void sync(uint64_t now) override;
    void reset() override;
    uint8_t read(uint16_t address) override;
    uint8_t peek(uint16_t address) override;
    void write(uint16_t address, uint8_t value) override;
    void write_bit(uint16_t address, uint8_t bit, bool set) override;
    void acknowledge(unsigned vector) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    struct Mode {
        uint32_t top;
        bool phase_correct;
        bool pwm;
        bool overflow_at_top;  // fast PWM; the others overflow at the largest count, or back at 0
    };
    Mode mode() const;
    uint32_t prescale() const;
    uint32_t largest() const {
        return at_.wide ? 0xFFFF : 0xFF;
    }
    uint32_t value(uint16_t low) const;

    // Counts up to `now`, setting flags; then plans the next event.
    void advance(uint64_t now);
    // The timer clocks until the counter next does something, at least 1.
    uint32_t to_boundary(const Mode& mode) const;
    void step(uint32_t ticks, const Mode& mode, uint8_t& flags);
    void plan();
    void update_lines();

    const TimerLayout& at_;
    uint64_t epoch_ = 0;   // when the prescaler started from 0
    uint64_t synced_ = 0;  // the time `count_` is right for
    uint32_t count_ = 0;
    bool down_ = false;
    uint8_t wanted_ = 0;  // the flags whose interrupt was ever enabled: only those are worth an event
    uint8_t temp_ = 0;
    uint64_t event_ = kNever;
};

}  // namespace sim::atmega32c1
