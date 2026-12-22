// The instructions' semantics on a bare machine: results, flags and cycles from the instruction set manual, on every
// engine.
#include <array>

#include "avr/assembler.h"
#include "avr/machine.h"
#include "mctest/test.h"

using namespace sim::avr;

namespace {

constexpr std::array kEngines = {Engine::Interpreter, Engine::Block, Engine::Jit};

// Runs `program` until it reaches its end (an erased word) and gives the machine to `check`.
template <class Setup, class Check>
void run(Assembler& program, Setup&& setup, Check&& check) {
    const auto image = program.image();
    for (const Engine engine : kEngines) {
        Machine m(MachineConfig{.engine = engine, .jit_threshold = 1});
        m.load_flash(image);
        m.reset();
        setup(m);
        const Stop stop = m.run_until(100'000);
        CHECK(stop.kind == StopKind::Illegal);
        check(m);
    }
}

uint8_t flags(const Machine& m) {
    return m.cpu().data[kSreg];
}

}  // namespace

TEST(add_and_adc_set_the_carries) {
    Assembler a;
    a.rk(Op::Ldi, 16, 0xFF);
    a.rk(Op::Ldi, 17, 0x01);
    a.rk(Op::Ldi, 18, 0x7F);
    a.rk(Op::Ldi, 19, 0x00);
    a.rr(Op::Add, 16, 17);  // 0: C H Z
    a.rr(Op::Adc, 18, 19);  // 0x80: H V N, S = 0
    run(a, [](Machine&) {}, [](Machine& m) {
        CHECK_EQ(m.cpu().data[16], 0);
        CHECK_EQ(m.cpu().data[18], 0x80);
        CHECK_EQ(flags(m), sreg::kH | sreg::kV | sreg::kN);
        CHECK_EQ(m.now(), 6u);
    });
}

TEST(a_16_bit_compare_keeps_zero_only_if_both_bytes_were) {
    for (const uint8_t low : {uint8_t(0x34), uint8_t(0x35)}) {
        Assembler a;
        a.rk(Op::Ldi, 24, low);
        a.rk(Op::Ldi, 25, 0x12);
        a.rk(Op::Ldi, 18, 0x12);
        a.rk(Op::Cpi, 24, 0x34);
        a.rr(Op::Cpc, 25, 18);
        run(a, [](Machine&) {}, [low](Machine& m) { CHECK_EQ(flags(m), low == 0x34 ? sreg::kZ : 0); });
    }
}

TEST(sbiw_borrows_across_the_bytes) {
    Assembler a;
    a.rk(Op::Ldi, 26, 0x00);
    a.rk(Op::Ldi, 27, 0x80);
    a.rk(Op::Sbiw, 26, 1);  // 0x8000 - 1 overflows
    run(a, [](Machine&) {}, [](Machine& m) {
        CHECK_EQ(m.cpu().word(26), 0x7FFF);
        CHECK_EQ(flags(m), sreg::kV | sreg::kS);
        CHECK_EQ(m.now(), 4u);
    });
}

TEST(multiplies) {
    Assembler a;
    a.rk(Op::Ldi, 16, 0xFE);  // -2
    a.rk(Op::Ldi, 17, 0x03);
    a.rr(Op::Muls, 16, 17);
    a.rr(Op::Movw, 2, 0);
    a.rr(Op::Mul, 16, 17);
    a.rr(Op::Movw, 4, 0);
    a.rr(Op::Fmulsu, 16, 17);
    run(a, [](Machine&) {}, [](Machine& m) {
        CHECK_EQ(m.cpu().word(2), 0xFFFA);
        CHECK_EQ(m.cpu().word(4), 0x02FA);
        CHECK_EQ(m.cpu().word(0), 0xFFF4);
        CHECK(m.cpu().flag(sreg::kC));
    });
}

TEST(a_skip_costs_what_it_skips) {
    Assembler a;
    a.rk(Op::Ldi, 16, 0x01);
    a.rb(Op::Sbrc, 16, 0);  // not skipped: 1
    a.rk(Op::Ldi, 17, 0x11);
    a.rb(Op::Sbrs, 16, 0);  // skips two words: 3
    a.rk(Op::Lds, 17, 0x0100);
    a.rr(Op::Cpse, 16, 16);  // skips one word: 2
    a.rk(Op::Ldi, 17, 0x33);
    run(a, [](Machine&) {}, [](Machine& m) {
        CHECK_EQ(m.cpu().data[17], 0x11);
        CHECK_EQ(m.now(), 1u + 1 + 1 + 3 + 2);
    });
}

TEST(calls_push_the_return_address_high_byte_last) {
    Assembler a;
    const auto f = a.label();
    const auto end = a.label();
    a.to(Op::Call, f);  // returns to word 2
    a.to(Op::Rjmp, end);
    a.bind(f);
    a.r(Op::Pop, 20);
    a.r(Op::Pop, 21);
    a.r(Op::Push, 21);
    a.r(Op::Push, 20);
    a.op(Op::Ret);
    a.bind(end);
    run(a, [](Machine&) {}, [](Machine& m) {
        CHECK_EQ(m.cpu().data[20], 0);  // the high byte is on top
        CHECK_EQ(m.cpu().data[21], 2);
        CHECK_EQ(m.cpu().sp(), 0x08FF);
        CHECK_EQ(m.now(), 4u + 8 + 4 + 2);
    });
}

TEST(loads_and_stores_through_the_pointers) {
    Assembler a;
    a.rk(Op::Ldi, 26, 0x00);
    a.rk(Op::Ldi, 27, 0x02);
    a.rk(Op::Ldi, 16, 0xA5);
    a.rk(Op::Ldi, 17, 0x5A);
    a.mem(Op::StInc, 16, kX);
    a.mem(Op::StInc, 17, kX);
    a.rr(Op::Movw, 28, 26);
    a.mem(Op::LdDec, 18, kY);
    a.mem(Op::LdDec, 19, kY);
    a.rr(Op::Movw, 30, 28);
    a.mem(Op::Std, 16, kZ, 63);
    a.mem(Op::Ldd, 20, kY, 63);
    run(a, [](Machine&) {}, [](Machine& m) {
        CHECK_EQ(m.cpu().data[0x200], 0xA5);
        CHECK_EQ(m.cpu().data[0x201], 0x5A);
        CHECK_EQ(m.cpu().data[18], 0x5A);
        CHECK_EQ(m.cpu().data[19], 0xA5);
        CHECK_EQ(m.cpu().data[20], 0xA5);
        CHECK_EQ(m.cpu().data[0x23F], 0xA5);
        CHECK_EQ(m.cpu().word(26), 0x202);
        CHECK_EQ(m.cpu().word(28), 0x200);
    });
}

TEST(the_registers_are_data_addresses_too) {
    Assembler a;
    a.rk(Op::Ldi, 26, 5);
    a.rk(Op::Ldi, 27, 0);
    a.rk(Op::Ldi, 16, 0x77);
    a.mem(Op::StX, 16, kX);    // r5
    a.rk(Op::Lds, 17, 0x0005);
    a.rk(Op::Ldi, 26, 26);
    a.mem(Op::StX, 16, kX);    // the pointer itself
    run(a, [](Machine&) {}, [](Machine& m) {
        CHECK_EQ(m.cpu().data[5], 0x77);
        CHECK_EQ(m.cpu().data[17], 0x77);
        CHECK_EQ(m.cpu().data[26], 0x77);
    });
}

TEST(lpm_reads_the_flash) {
    Assembler a;
    a.rk(Op::Ldi, 30, 8);
    a.rk(Op::Ldi, 31, 0);
    a.mem(Op::LpmInc, 16, kZ);
    a.mem(Op::Lpm, 17, kZ);
    a.word(0x940B);  // word 4: undefined, so the run stops here
    run(a, [](Machine&) {}, [](Machine& m) {
        CHECK_EQ(m.cpu().data[16], 0x0B);
        CHECK_EQ(m.cpu().data[17], 0x94);
        CHECK_EQ(m.cpu().word(30), 9);
        CHECK_EQ(m.now(), 8u);
    });
}

TEST(sreg_can_hold_what_no_instruction_sets) {
    // S is N ^ V after an ALU operation, but OUT and CLS can make it anything
    Assembler a;
    a.rk(Op::Ldi, 16, sreg::kS | sreg::kT);
    a.rk(Op::Out, 16, kSreg);
    a.rk(Op::In, 17, kSreg);
    a.flag(Op::Bset, 2);
    a.rb(Op::Bld, 18, 3);
    run(a, [](Machine& m) { m.cpu().data[18] = 0; }, [](Machine& m) {
        CHECK_EQ(m.cpu().data[17], sreg::kS | sreg::kT);
        CHECK_EQ(flags(m), sreg::kS | sreg::kT | sreg::kN);
        CHECK_EQ(m.cpu().data[18], 0x08);
    });
}
