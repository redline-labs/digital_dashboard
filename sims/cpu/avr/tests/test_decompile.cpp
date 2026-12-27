// The decompiler over the AVR's lifter, on functions assembled here as avr-gcc writes them. What is asserted is what the
// C says, not how it is spaced: names of temporaries and types that nothing settles are the decompiler's to choose.
#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "avr/assembler.h"
#include "avr/language.h"
#include "avr/program.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::avr;

namespace {

constexpr uint32_t kStart = 0x80;  // in words
constexpr uint32_t kAt = 2 * kStart;
constexpr std::array<decompile::Range, 1> kIo{{{kDataBase + 0x20, kDataBase + 0x5C}}};
constexpr Chip kChip{kIo, {}, {kDataBase + 0x100, kDataBase + 0x8FF}};
constexpr decompile::Language kLanguage = gcc_language("test", kChip);

using Declare = std::function<void(decompile::Decompiler&)>;

// The function that `write` assembles at kAt, with what `declare` says first; its C without spaces.
decompile::Function function_of(const std::function<void(Assembler&)>& write, const Declare& declare = {},
                                const std::vector<decompile::Callee>& callees = {}) {
    Assembler a;
    a.org(kStart);
    write(a);
    const std::vector<uint16_t> words = a.finish();
    const auto flash = std::make_unique<Flash>();
    std::ranges::copy(words, flash->begin());
    avr::Program program(kLanguage, *flash, uint32_t(2 * words.size()));
    decompile::Decompiler decompiler(program);
    if (declare) {
        declare(decompiler);
    }
    decompile::Function f = decompiler.decompile(kAt, callees);
    CHECK_EQ(decompiler.decompile(kAt, callees).c, f.c);  // it leaves nothing behind
    std::erase_if(f.c, [](char c) { return c == ' ' || c == '\n'; });
    return f;
}
std::string c_of(const std::function<void(Assembler&)>& write, const Declare& declare = {}) {
    return function_of(write, declare).c;
}
void says(const std::string& c, const std::string& what) {
    mctest::check(c.contains(what), "\"" + what + "\" in " + c);
}
void does_not_say(const std::string& c, const std::string& what) {
    mctest::check(!c.contains(what), "no \"" + what + "\" in " + c);
}

// Z = r25:r24 + base, as the compiler adds a constant: by subtracting its negative
void add_to_z(Assembler& a, uint16_t base) {
    const auto negative = uint16_t(-base);
    a.rk(Op::Subi, 30, negative & 0xFF);
    a.rk(Op::Sbci, 31, negative >> 8);
}

}  // namespace

TEST(arguments_results_and_a_signed_comparison) {
    const std::string c = c_of([](Assembler& a) {
        const auto end = a.label();
        a.rr(Op::Cp, 24, 22);
        a.rr(Op::Cpc, 25, 23);
        a.to(Op::Brbc, end, 4);  // BRGE
        a.rr(Op::Movw, 24, 22);
        a.bind(end);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) { d.declare_function(kAt, "max"); });
    says(c, "int16_tmax(int16_tparam_1,int16_tparam_2)");
    says(c, "param_1<param_2");
    says(c, "returnparam_");
}

TEST(a_long_is_one_value) {
    const std::string c = c_of([](Assembler& a) {
        a.rr(Op::Add, 22, 18);
        a.rr(Op::Adc, 23, 19);
        a.rr(Op::Adc, 24, 20);
        a.rr(Op::Adc, 25, 21);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) { d.declare_function(kAt, "sum", "uint32_t sum(uint32_t a, uint32_t b)"); });
    says(c, "returna+b;");
}

TEST(a_byte_and_its_sign) {
    const std::string c = c_of([](Assembler& a) {
        a.rr(Op::Eor, 25, 25);
        a.rb(Op::Sbrc, 24, 7);
        a.r(Op::Com, 25);
        a.rk(Op::Adiw, 24, 5);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) { d.declare_function(kAt, "f", "int16_t f(int8_t a)"); });
    says(c, "returna+5;");
}

TEST(variables_on_the_stack_and_saved_registers) {
    // f(x) { int v = x; g(&v); return v; }
    const std::string c = c_of([](Assembler& a) {
        a.r(Op::Push, 28);
        a.r(Op::Push, 29);
        a.rk(Op::Rcall, 0, 0);  // two bytes of room
        a.rk(Op::In, 28, kSpl);
        a.rk(Op::In, 29, kSph);
        a.mem(Op::Std, 25, kY, 2);
        a.mem(Op::Std, 24, kY, 1);
        a.rr(Op::Movw, 24, 28);
        a.rk(Op::Adiw, 24, 1);
        a.rk(Op::Call, 0, 0x400);
        a.mem(Op::Ldd, 24, kY, 1);
        a.mem(Op::Ldd, 25, kY, 2);
        a.r(Op::Pop, 0);
        a.r(Op::Pop, 0);
        a.r(Op::Pop, 29);
        a.r(Op::Pop, 28);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) { d.declare_function(0x800, "g", "void g(int16_t *p)"); });
    says(c, "=param_1;g(&");
    says(c, "return");
    does_not_say(c, "CONCAT");
    does_not_say(c, "in_Y");  // saving r28 and r29 is not something the function does
    does_not_say(c, "unaff_");
}

TEST(arguments_on_the_stack) {
    const std::string c = c_of([](Assembler& a) {
        a.r(Op::Push, 28);
        a.r(Op::Push, 29);
        a.rk(Op::In, 28, kSpl);
        a.rk(Op::In, 29, kSph);
        a.mem(Op::Ldd, 24, kY, 5);
        a.mem(Op::Ldd, 25, kY, 6);
        a.r(Op::Pop, 29);
        a.r(Op::Pop, 28);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) {
        d.declare_function(kAt, "f", "uint16_t f(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint16_t e, uint16_t x)");
    });
    says(c, "returnx;");
}

TEST(arguments_on_the_stack_for_another_function) {
    const std::string c = c_of([](Assembler& a) {
        a.rk(Op::Ldi, 24, 0x34);
        a.rk(Op::Ldi, 25, 0x12);
        a.r(Op::Push, 25);
        a.r(Op::Push, 24);
        a.rk(Op::Call, 0, 0x400);
        a.r(Op::Pop, 0);
        a.r(Op::Pop, 0);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) {
        d.declare_function(0x800, "g", "void g(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint16_t e, uint16_t x)");
    });
    says(c, ",0x1234);");
    // PUSH r24; CALL g; POP r24; RET: what was put down before the call is there behind it
    says(c_of([](Assembler& a) {
        a.r(Op::Push, 24);
        a.rk(Op::Call, 0, 0x400);
        a.r(Op::Pop, 24);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) {
        d.declare_function(0x800, "g", "void g(void)");
        d.declare_function(kAt, "f", "uint8_t f(uint8_t kept)");
    }), "returnkept;");
}

TEST(an_interrupt_saves_what_it_uses) {
    const std::string c = c_of([](Assembler& a) {
        a.r(Op::Push, 1);
        a.r(Op::Push, 0);
        a.rk(Op::In, 0, kSreg);
        a.r(Op::Push, 0);
        a.rr(Op::Eor, 1, 1);
        a.r(Op::Push, 24);
        a.rk(Op::Lds, 24, 0x200);
        a.r(Op::Inc, 24);
        a.rk(Op::Sts, 24, 0x200);
        a.r(Op::Pop, 24);
        a.r(Op::Pop, 0);
        a.rk(Op::Out, 0, kSreg);
        a.r(Op::Pop, 0);
        a.r(Op::Pop, 1);
        a.op(Op::Reti);
    }, [](decompile::Decompiler& d) {
        d.declare_function(kAt, "tick", "void tick(void)");
        d.declare_data(kDataBase + 0x200, "ticks", "uint8_t");
    });
    says(c, "ticks=ticks+1;");
    does_not_say(c, "in_");
}

namespace {
// uint16_t f(uint8_t i) { return table[i]; }, the table at `base`
void reads_a_table(Assembler& a, uint16_t base) {
    a.rk(Op::Ldi, 25, 0);
    a.rr(Op::Movw, 30, 24);
    a.rr(Op::Add, 30, 30);
    a.rr(Op::Adc, 31, 31);
    add_to_z(a, base);
    a.mem(Op::Ldd, 24, kZ, 0);
    a.mem(Op::Ldd, 25, kZ, 1);
    a.op(Op::Ret);
}
bool refers(const decompile::Function& f, uint32_t to) {
    return std::ranges::any_of(f.references, [to](const decompile::Reference& r) { return r.to == to; });
}
}  // namespace

TEST(a_table_by_its_name) {
    const auto f = [](uint16_t base, const Declare& declare = {}) {
        return function_of([base](Assembler& a) { reads_a_table(a, base); }, declare);
    };
    const Declare speeds = [](decompile::Decompiler& d) { d.declare_data(kDataBase + 0x275, "speeds", "uint16_t[30]"); };
    const decompile::Function named = f(0x275, speeds);
    says(named.c, "returnspeeds[param_1];");
    CHECK(refers(named, kDataBase + 0x275));
    // table[i - 1]
    says(f(0x277, speeds).c, "returnspeeds[param_1+1];");
    // nothing is known of it, but this is where the memory is
    const decompile::Function unnamed = f(0x275);
    says(unnamed.c, "Ram00800275)[param_1]");
    CHECK(refers(unnamed, kDataBase + 0x275));
    // a field of a table's elements
    says(function_of([](Assembler& a) { reads_a_table(a, 0x202); }, [](decompile::Decompiler& d) {
             d.add_types({{"pair_t", "struct pair_t { uint16_t low; uint16_t high; };"}});
             d.declare_data(kDataBase + 0x200, "pair", "pair_t");
         }).c, "pair.high");
}

TEST(a_number_beside_an_index_is_no_table) {
    // half of a variable
    const std::string inside = c_of([](Assembler& a) { reads_a_table(a, 0x276); }, [](decompile::Decompiler& d) {
        d.declare_data(kDataBase + 0x274, "count", "uint32_t");
    });
    does_not_say(inside, "count");
    // p[4], of a pointer whose type is not known: 8 is not an address
    const decompile::Function field = function_of([](Assembler& a) {
        a.rr(Op::Movw, 30, 24);
        a.mem(Op::Ldd, 24, kZ, 8);
        a.mem(Op::Ldd, 25, kZ, 9);
        a.op(Op::Ret);
    });
    says(field.c, "param_1+8)");
    CHECK(field.references.empty());
    // return i + 275h: not used as an address
    does_not_say(c_of([](Assembler& a) {
        a.rr(Op::Movw, 30, 24);
        add_to_z(a, 0x275);
        a.rr(Op::Movw, 24, 30);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) { d.declare_data(kDataBase + 0x275, "speeds", "uint16_t[30]"); }), "speeds");
}

TEST(a_table_in_the_flash) {
    const decompile::Function f = function_of([](Assembler& a) {
        a.rk(Op::Ldi, 25, 0);
        a.rr(Op::Movw, 30, 24);
        a.rr(Op::Add, 30, 30);
        a.rr(Op::Adc, 31, 31);
        add_to_z(a, 0x275);
        a.mem(Op::LpmInc, 24, kZ);
        a.mem(Op::Lpm, 25, kZ);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) {
        d.declare_data(0x275, "constants", "uint16_t[30]");
        d.declare_data(kDataBase + 0x275, "variables", "uint16_t[30]");  // the same number, in the other memory
    });
    says(f.c, "constants");
    does_not_say(f.c, "variables");
    CHECK(refers(f, 0x275) && !refers(f, kDataBase + 0x275));
}

TEST(a_pointer_that_is_a_constant_is_an_address) {
    const auto write = [](Assembler& a) {
        a.rk(Op::Ldi, 24, 0x2A);
        a.rk(Op::Ldi, 25, 0x02);
        a.rk(Op::Call, 0, 0x400);
        a.op(Op::Ret);
    };
    const Declare helper = [](decompile::Decompiler& d) { d.declare_function(0x800, "helper", "void helper(uint16_t *p)"); };
    const decompile::Function f = function_of(write, helper);
    says(f.c, "helper(&uRam0080022a)");
    CHECK(refers(f, kDataBase + 0x22A));
    says(c_of(write, [&](decompile::Decompiler& d) {
             helper(d);
             d.declare_data(kDataBase + 0x22A, "speed", "uint16_t");
         }), "helper(&speed)");
}

TEST(a_pointer_to_what_the_function_itself_writes) {
    const std::string c = c_of([](Assembler& a) {
        a.rk(Op::Sts, 24, 0x22A);
        a.rk(Op::Ldi, 24, 0x2A);
        a.rk(Op::Ldi, 25, 0x02);
        a.rk(Op::Call, 0, 0x400);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) { d.declare_function(0x800, "helper", "void helper(uint8_t *p)"); });
    says(c, "helper(&uRam0080022a)");
}

TEST(what_a_call_leaves_alone) {
    // a word kept in each of the registers that a callee may change, over a call to one that changes r24 only (but for
    // r23:r22, where half of a long result would be)
    for (const uint8_t kept : std::to_array<uint8_t>({18, 20, 26, 30})) {
        const auto write = [kept](Assembler& a) {
            a.rr(Op::Movw, kept, 24);
            a.rk(Op::Call, 0, kStart + 8);
            a.rr(Op::Movw, 24, kept);
            a.op(Op::Ret);
            a.org(kStart + 8);
            a.rk(Op::Ldi, 24, 1);
            a.op(Op::Ret);
        };
        says(c_of(write), "extraout_");
        std::vector<decompile::Callee> known{{.address = kAt + 16}};
        function_of(write, [&](decompile::Decompiler& d) { known.front().kept = d.decompile(kAt + 16).kept; });
        says(function_of(write, {}, known).c, "returnparam_1;");
    }
}

TEST(where_the_debugger_finds_a_word) {
    // r17:r16 = r25:r24; helper(); return r17:r16
    const decompile::Function f = function_of([](Assembler& a) {
        a.r(Op::Push, 16);
        a.r(Op::Push, 17);
        a.rr(Op::Movw, 16, 24);
        a.rk(Op::Call, 0, 0x400);
        a.rr(Op::Movw, 24, 16);
        a.r(Op::Pop, 17);
        a.r(Op::Pop, 16);
        a.op(Op::Ret);
    });
    const auto registers_at = [&f](uint32_t at) {
        std::string out;
        for (const decompile::Local& l : f.locals) {
            for (const decompile::Holder& h : l.holders) {
                if (l.name == "param_1" && std::ranges::any_of(h.code, [at](const decompile::Range& r) {
                        return r.first <= kAt + at && kAt + at <= r.last;
                    })) {
                    for (const std::string& r : h.registers) {
                        out += r + " ";
                    }
                }
            }
        }
        return out;
    };
    CHECK_EQ(registers_at(0), "r24 r25 ");  // each by itself, the low one first
    CHECK_EQ(registers_at(10), "r16 r17 ");  // behind the call
}

TEST(a_word_is_zero_if_both_its_halves_are) {
    const std::string c = c_of([](Assembler& a) {
        const auto end = a.label();
        a.rk(Op::Lds, 24, 0x200);
        a.rk(Op::Lds, 25, 0x201);
        a.rr(Op::Or, 24, 25);
        a.breq(end);
        a.rk(Op::Sts, 1, 0x201);  // = 0
        a.rk(Op::Sts, 1, 0x200);
        a.bind(end);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) { d.declare_data(kDataBase + 0x200, "left", "uint16_t"); });
    says(c, "if(left!=0){left=0;}");
}

TEST(a_jump_to_the_second_of_two_that_go_together) {
    // if (r20 == 0) add only the high bytes: the ADC is an instruction by itself there
    const std::string c = c_of([](Assembler& a) {
        const auto second = a.label();
        a.rr(Op::And, 20, 20);  // (clears no carry)
        a.flag(Op::Bclr, 0);
        a.breq(second);
        a.rr(Op::Add, 24, 22);
        a.bind(second);
        a.rr(Op::Adc, 25, 23);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) { d.declare_function(kAt, "f", "uint16_t f(uint16_t a, uint16_t b, uint8_t c)"); });
    says(c, "a+b");
    says(c, "(b>>8)");
}

TEST(a_table_of_jumps_is_a_switch) {
    const std::string c = c_of([](Assembler& a) {
        const auto table = a.label();
        const auto other = a.label();
        a.rk(Op::Cpi, 24, 4);
        a.to(Op::Brbc, other, 0);  // BRCC
        a.rk(Op::Ldi, 25, 0);
        a.rr(Op::Movw, 30, 24);
        add_to_z(a, uint16_t(kStart + 8));
        a.op(Op::Ijmp);
        a.word(0);
        a.bind(table);
        CHECK_EQ(a.pc(), kStart + 8);
        std::vector<Assembler::Label> cases;
        for (int k = 0; k < 4; k++) {
            cases.push_back(a.label());
            a.to(Op::Rjmp, cases.back());
        }
        for (const uint16_t result : std::to_array<uint16_t>({5, 3, 7, 2})) {
            a.bind(cases.front());
            cases.erase(cases.begin());
            a.rk(Op::Ldi, 24, result);
            a.op(Op::Ret);
        }
        a.bind(other);
        a.rk(Op::Ldi, 24, 9);
        a.op(Op::Ret);
    }, [](decompile::Decompiler& d) { d.declare_function(kAt, "f", "uint8_t f(uint8_t a)"); });
    says(c, "switch(");
    for (const char* const result : {"return5;", "return3;", "return7;", "return2;", "return9;"}) {
        says(c, result);
    }
}

TEST(what_only_the_machine_does_has_its_name) {
    const std::string c = c_of([](Assembler& a) {
        a.rk(Op::In, 25, kSreg);
        a.cli();
        a.rk(Op::Sts, 24, 0x200);
        a.rk(Op::Out, 25, kSreg);
        a.op(Op::Wdr);
        a.op(Op::Sleep);
        a.op(Op::Ret);
    });
    const std::vector<std::string> order{"read_status()", "disable_interrupts()", "Ram00800200=", "write_status(",
                                         "reset_watchdog()", "sleep()"};
    size_t at = 0;
    for (const std::string& each : order) {
        at = c.find(each, at);
        mctest::check(at != std::string::npos, each + " in its place in " + c);
    }
}

TEST(no_code_is_an_error_and_not_a_crash) {
    for (const uint32_t at : {uint32_t{kAt}, uint32_t{kAt + 1}, uint32_t{0x10'0000}, kDataBase + 0x200, 0xFFFF'FFFEu}) {
        const auto flash = std::make_unique<Flash>();
        std::ranges::fill(*flash, uint16_t{0xFFFF});
        avr::Program program(kLanguage, *flash);
        CHECK_EQ(program.instruction(at).length, 0U);
        std::array<uint8_t, 4> bytes{};
        CHECK_EQ(program.read(at, bytes), at < kAt + 2);
        decompile::Decompiler decompiler(program);
        try {
            says(decompiler.decompile(at).c, "halt_baddata()");
        } catch (const std::runtime_error& e) {
            CHECK(e.what()[0] != '\0');
        }
    }
    // the last instruction there is, and one cut in half by the end
    const auto flash = std::make_unique<Flash>();
    avr::Program program(kLanguage, *flash, 0x100);
    CHECK_EQ(program.instruction(0xFE).length, 2U);
    CHECK_EQ(program.instruction(0x100).length, 0U);
    (*flash)[0x7F] = 0x940C;  // JMP
    CHECK_EQ(program.instruction(0xFE).length, 0U);
}

TEST(the_vectors_say_where_the_hardware_goes) {
    Flash flash{};
    std::ranges::fill(flash, uint16_t{0xFFFF});
    flash[0] = 0x940C, flash[1] = 0x0200;  // JMP 400h
    flash[2] = 0x940C, flash[3] = 0x0100;
    flash[4] = 0x940C, flash[5] = 0x0200;  // the same again
    flash[6] = 0xC0F9;                     // RJMP +F9h: word 100h
    flash[8] = 0x940C, flash[9] = 0x0300;  // behind the last
    CHECK(vector_targets(flash, 4) == std::vector<uint32_t>({0x200, 0x400}));
    CHECK(vector_targets(flash, 0).empty());
}
