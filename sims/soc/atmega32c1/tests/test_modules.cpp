// The ports, the timers, the EEPROM, the watchdog and the vectors' place.
#include <array>
#include <stdexcept>
#include <vector>

#include "bench.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::atmega32c1;
using avr::Op;

TEST(ports_inputs_pull_ups_and_outputs) {
    Bench b;
    const Pin pin{Port::C, 5};
    CHECK_EQ(b.r(reg::PINC), 0);
    b.w(reg::PORTC, 0x20);
    CHECK_EQ(b.r(reg::PINC), 0x20);
    b.soc.ports->drive(pin, false);
    CHECK_EQ(b.r(reg::PINC), 0);
    b.soc.ports->drive(pin, std::nullopt);
    CHECK_EQ(b.r(reg::PINC), 0x20);
    b.w(reg::MCUCR, 0x10);  // PUD
    CHECK_EQ(b.r(reg::PINC), 0);
    b.w(reg::MCUCR, 0x00);
    CHECK_EQ(b.r(reg::PINC), 0x20);

    std::vector<std::pair<uint8_t, uint8_t>> seen;
    b.soc.ports->on_output = [&](Port port, uint8_t before, uint8_t after, uint64_t) {
        CHECK(port == Port::C);
        seen.emplace_back(before, after);
    };
    b.w(reg::PORTC, 0x00);
    seen.clear();
    b.w(reg::DDRC, 0x01);
    b.w(reg::PORTC, 0x01);
    b.w(reg::PINC, 0x01);  // toggles
    CHECK(!b.soc.ports->level({Port::C, 0}));
    CHECK_EQ(seen.size(), 3u);
    CHECK_EQ(seen[0].second, 0x00);  // an output now, at the level it had
    CHECK_EQ(seen[1].second, 0x01);
    CHECK_EQ(seen[2].second, 0x00);
}

// A program that shifts a byte out by hand: a data pin, a clock, and a pin that stays an input. Only the clock's rising
// edges and one falling edge are listened to; what the board then hears, and PIN, must be the same on every engine and
// with nothing filtered.
TEST(only_the_edges_listened_to_are_reported) {
    constexpr uint8_t kData = 0x02;
    constexpr uint8_t kClock = 0x04;
    constexpr uint8_t kStrobe = 0x08;
    avr::Assembler a;
    a.rk(Op::Ldi, 16, kData | kClock | kStrobe);
    a.rk(Op::Out, 16, reg::DDRB);
    const auto loop = a.here();
    a.r(Op::Inc, 17);
    a.io(Op::Cbi, reg::PORTB, 1);
    a.rb(Op::Sbrc, 17, 0);
    a.io(Op::Sbi, reg::PORTB, 1);
    a.io(Op::Sbi, reg::PORTB, 2);
    a.io(Op::Cbi, reg::PORTB, 2);
    a.io(Op::Sbi, reg::PORTB, 3);
    a.io(Op::Cbi, reg::PORTB, 3);
    a.io(Op::Sbi, reg::PORTB, 0);  // the input's pull-up: the board holds the pin low, and PIN must say so
    a.rk(Op::In, 18, reg::PINB);
    a.rr(Op::Add, 19, 18);
    a.io(Op::Cbi, reg::PORTB, 0);
    a.to(Op::Rjmp, loop);

    struct Heard {
        std::vector<std::array<uint64_t, 3>> edges;
        uint8_t sum = 0;
        uint64_t reports = 0;
        bool operator==(const Heard&) const = default;
    };
    const auto run = [&](avr::Engine engine, bool filtered) {
        Bench b({.fuses = {.boot_start = 0x3800, .reset_to_boot = false}, .engine = engine});
        Heard h;
        b.soc.ports->drive({Port::B, 0}, false);
        b.soc.ports->on_output = [&](Port, uint8_t before, uint8_t after, uint64_t now) {
            h.reports += filtered ? 1 : 0;
            if ((~before & after & kClock) || (before & ~after & kStrobe)) {
                h.edges.push_back({before, after, now});
            }
        };
        if (filtered) {
            b.soc.ports->listen(Port::B, kClock, kStrobe);
        }
        b.load(a);
        b.run(20'000);
        // the masks are not in a snapshot: loading one must bring them back
        const auto snapshot = b.soc.m.snapshot();
        b.run(5'000);
        b.soc.m.restore(snapshot);
        b.run(20'000);
        h.sum = b.r(19);
        return h;
    };
    const Heard all = run(avr::Engine::Interpreter, false);
    const Heard some = run(avr::Engine::Interpreter, true);
    CHECK(all.edges.size() > 1000);
    CHECK(all.edges == some.edges);
    CHECK_EQ(all.sum, some.sum);
    CHECK(some.reports <= some.edges.size() + 1);  // and DDR's write
    CHECK(run(avr::Engine::Block, true) == some);
    CHECK(run(avr::Engine::Jit, true) == some);
}

TEST(timer0_compare_interrupt_every_millisecond) {
    Bench b;
    avr::Assembler a;
    const auto start = a.label();
    a.to(Op::Jmp, start);
    a.org(vector::kT0CompareA * 2);
    a.r(Op::Inc, 20);
    a.op(Op::Reti);
    a.org(0x100);
    a.bind(start);
    a.rk(Op::Ldi, 16, 124);
    a.rk(Op::Out, 16, reg::OCR0A);
    a.rk(Op::Ldi, 16, 0x02);  // CTC
    a.rk(Op::Out, 16, reg::TCCR0A);
    a.rk(Op::Sts, 16, reg::TIMSK0);
    a.rk(Op::Ldi, 16, 0x03);  // clk/64
    a.rk(Op::Out, 16, reg::TCCR0B);
    a.sei();
    const auto loop = a.here();
    a.to(Op::Rjmp, loop);
    b.load(a);
    b.run(8000 * 50 + 4000);
    CHECK_EQ(b.soc.m.cpu().data[20], 50);
    CHECK_EQ(b.r(reg::TIFR0) & 0x02, 0);  // taking the interrupt clears the flag
    CHECK(b.r(reg::TCNT0) <= 124);
}

TEST(timer0_flags_clear_by_writing_a_one) {
    Bench b;
    b.w(reg::OCR0A, 10);
    b.w(reg::TCCR0B, 0x01);
    b.run(300);
    CHECK_EQ(b.r(reg::TIFR0) & 0x03, 0x03);
    b.w(reg::TIFR0, 0x02);
    CHECK_EQ(b.r(reg::TIFR0) & 0x03, 0x01);
}

TEST(timer1_pwm_duty) {
    Bench b;
    using Output = Timer::Output;
    CHECK(!b.soc.timer1->high_fraction(Output::A).has_value());
    b.w(reg::OCR1AH, 0);
    b.w(reg::OCR1AL, 51);
    b.w(reg::OCR1BH, 0);
    b.w(reg::OCR1BL, 255);
    b.w(reg::TCCR1A, 0xE1);  // 8 bits, phase correct; A inverted, B not
    b.w(reg::TCCR1B, 0x01);
    CHECK(std::abs(b.soc.timer1->high_fraction(Output::A).value() - 0.8) < 1e-9);
    CHECK_EQ(b.soc.timer1->high_fraction(Output::B).value(), 1.0);
}

TEST(timer1_sixteen_bit_access_through_temp) {
    Bench b;
    b.w(reg::OCR1AH, 0x12);
    b.w(reg::OCR1AL, 0x34);
    CHECK_EQ(b.r(reg::OCR1AL), 0x34);
    CHECK_EQ(b.r(reg::OCR1AH), 0x12);
    b.w(reg::TCCR1B, 0x01);
    b.run(1000);
    const uint8_t low = b.r(reg::TCNT1L);
    b.run(1000);
    CHECK_EQ(((b.r(reg::TCNT1H) << 8) | low) / 100, 10);  // the high byte is the one latched with the low
}

TEST(eeprom_writes_need_the_sequence_and_take_time) {
    Bench b;
    const std::vector<uint8_t> image = {1, 2, 3};
    b.soc.eeprom->load_image(image);
    const auto read = [&b](uint16_t address) {
        b.w(reg::EEARH, uint8_t(address >> 8));
        b.w(reg::EEARL, uint8_t(address));
        b.w(reg::EECR, 0x01);
        return b.r(reg::EEDR);
    };
    CHECK_EQ(read(2), 3);
    CHECK_EQ(read(3), 0xFF);
    b.w(reg::EEDR, 0x5A);
    b.w(reg::EECR, 0x02);  // without EEMWE
    b.run(80'000);
    CHECK_EQ(b.soc.eeprom->contents()[3], 0xFF);
    b.w(reg::EECR, 0x04);
    b.run(10);
    b.w(reg::EECR, 0x02);  // too late
    CHECK_EQ(b.r(reg::EECR) & 0x02, 0);
    b.w(reg::EECR, 0x04);
    b.w(reg::EECR, 0x02);
    CHECK_EQ(b.r(reg::EECR) & 0x02, 0x02);
    b.run(80'000);
    CHECK_EQ(b.r(reg::EECR) & 0x02, 0);
    CHECK_EQ(b.soc.eeprom->contents()[3], 0x5A);
    b.soc.m.reset();
    CHECK_EQ(read(3), 0x5A);

    bool threw = false;
    try {
        b.soc.eeprom->load_image(std::vector<uint8_t>(kEepromSize + 1));
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

TEST(watchdog_bites_unless_fed) {
    Bench b;
    const auto arm = [&b] {
        b.w(reg::WDTCSR, 0x18);
        b.w(reg::WDTCSR, 0x08);  // reset, 16 ms
    };
    arm();
    b.run(8000 * 10);
    CHECK_EQ(b.soc.system->watchdog_resets(), 0u);
    b.run(8000 * 10);
    CHECK_EQ(b.soc.system->watchdog_resets(), 1u);
    CHECK_EQ(b.r(reg::MCUSR), 0x08);

    avr::Assembler a;
    const auto loop = a.here();
    a.op(Op::Wdr);
    a.to(Op::Rjmp, loop);
    b.load(a);
    arm();
    b.run(8000 * 100);
    CHECK_EQ(b.soc.system->watchdog_resets(), 1u);
}

TEST(reset_and_vectors_in_the_boot_section) {
    Bench b(Config{.fuses = {.boot_start = 0x3800, .reset_to_boot = true}});
    CHECK_EQ(b.soc.m.cpu().pc, 0x3800);
    CHECK_EQ(b.soc.m.vector_base(), 0u);
    b.w(reg::MCUCR, 0x02);  // IVSEL without IVCE does nothing
    CHECK_EQ(b.soc.m.vector_base(), 0u);
    b.w(reg::MCUCR, 0x01);
    b.w(reg::MCUCR, 0x02);
    CHECK_EQ(b.soc.m.vector_base(), 0x3800u);
}

TEST(registers_nobody_models_are_storage) {
    Bench b;
    b.w(reg::ADCSRA, 0x87);
    CHECK_EQ(b.r(reg::ADCSRA), 0x87);
    b.w(0x0FFF, 1);  // past the SRAM
    b.r(0x0FFF);
}
