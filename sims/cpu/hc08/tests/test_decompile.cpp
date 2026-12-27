// The decompiler over the CPU08's lifter, on functions written here as Cosmic's compiler writes them. What is asserted is
// what the C says, not how it is spaced: names of temporaries and types that nothing settles are the decompiler's to choose.
#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "hc08/image.h"
#include "hc08/language.h"
#include "hc08/program.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::hc08;

namespace {

constexpr uint16_t kAt = 0x8000;
constexpr uint16_t kOther = 0x9000;
constexpr std::array<decompile::Range, 1> kIo{{{0x00, 0x3F}}};
constexpr std::array<decompile::ChipRegister, 2> kNamed{{{"PTB", 0x01, 1}, {"T1MOD", 0x23, 2}}};
constexpr decompile::Language kLanguage = cosmic_language("test", {kIo, kNamed, {0x100, 0xFFFF}});

using Code = std::vector<uint8_t>;
using Declare = std::function<void(decompile::Decompiler&)>;

Image image_of(const std::map<uint16_t, Code>& parts) {
    Image image;
    for (const auto& [at, bytes] : parts) {
        image.segments.push_back({at, bytes});
    }
    return image;
}

// The function at kAt, with what `declare` says first; its C without spaces.
decompile::Function function_of(const std::map<uint16_t, Code>& parts, const Declare& declare = {}) {
    hc08::Program program(kLanguage, image_of(parts));
    decompile::Decompiler decompiler(program);
    if (declare) {
        declare(decompiler);
    }
    decompile::Function f = decompiler.decompile(kAt);
    CHECK_EQ(decompiler.decompile(kAt).c, f.c);  // it leaves nothing behind
    std::erase_if(f.c, [](char c) { return c == ' ' || c == '\n'; });
    return f;
}
std::string c_of(const Code& code, const Declare& declare = {}) {
    return function_of({{kAt, code}}, declare).c;
}
void says(const std::string& c, const std::string& what) {
    mctest::check(c.contains(what), "\"" + what + "\" in " + c);
}
void does_not_say(const std::string& c, const std::string& what) {
    mctest::check(!c.contains(what), "no \"" + what + "\" in " + c);
}

}  // namespace

TEST(an_int_comes_in_x_a_and_goes_back_there) {
    const std::string c = c_of({
        0xAB, 5,     // ADD #5
        0x24, 1,     // BCC over
        0x5C,        // INCX
        0x81,        // RTS
    }, [](decompile::Decompiler& d) { d.declare_function(kAt, "f", "uint16_t f(uint16_t a)"); });
    says(c, "returna+5;");
}

TEST(arguments_on_the_stack) {
    // the second is an int at 3,SP: a + b
    const std::string c = c_of({
        0x9E, 0xEB, 4,  // ADD 4,SP
        0x87,           // PSHA
        0x9F,           // TXA
        0x9E, 0xE9, 4,  // ADC 4,SP: its high byte, with one byte pushed
        0x97, 0x86,     // TAX; PULA
        0x81,
    }, [](decompile::Decompiler& d) { d.declare_function(kAt, "f", "int16_t f(int16_t a, int16_t b)"); });
    says(c, "returna+b;");
    does_not_say(c, "Stack");
}

TEST(arguments_on_the_stack_for_another_function) {
    const Code code{
        0xA6, 0x34, 0x87,        // LDA #34; PSHA
        0xA6, 0x12, 0x87,        // LDA #12; PSHA
        0xA6, 0x02, 0xAE, 0x03,  // LDA #2; LDX #3
        0xCD, 0x90, 0x00,        // JSR 9000
        0xA7, 2,                 // AIS #2
        0x81,
    };
    const decompile::Function f = function_of({{kAt, code}}, [](decompile::Decompiler& d) {
        d.declare_function(kOther, "g", "void g(uint16_t a, uint16_t b)");
    });
    says(f.c, "g(0x302,0x1234);");
    CHECK(f.warnings.empty());  // (nothing about a stack pointer that was set)
}

TEST(a_pointer_from_memory) {
    // p->b, by way of A and H
    const std::string c = c_of({
        0xC6, 0x02, 0x00, 0xCE, 0x02, 0x01,  // LDA 200; LDX 201
        0x87, 0x8A,                          // PSHA; PULH
        0xE6, 2,                             // LDA 2,X
        0x81,
    }, [](decompile::Decompiler& d) {
        d.add_types({{"thing_t", "struct thing_t { uint16_t a; uint8_t b; };"}});
        d.declare_data(0x200, "p", "thing_t *");
        d.declare_function(kAt, "f", "uint8_t f(void)");
    });
    says(c, "returnp->b;");
}

TEST(a_word_that_goes_through_x_a_and_h_x) {
    // *q = n + *n, which has X in both
    const std::string c = c_of({
        0x89, 0x8A, 0x97,        // PSHX; PULH; TAX
        0xEE, 1, 0xF6,           // LDX 1,X; LDA ,X: not a word's load, for X is new
        0x81,
    }, [](decompile::Decompiler& d) { d.declare_function(kAt, "f", "uint8_t f(uint8_t *n)"); });
    does_not_say(c, "CONCAT12");
    does_not_say(c, "unkuint3");
}

TEST(x_a_of_two_words_that_share_x) {
    // LDHX 82; AIX #-2; LDA 80; RTS: H:X and X:A overlap
    const std::string c = c_of({0x55, 0x82, 0xAF, 0xFE, 0xB6, 0x80, 0x81},
                               [](decompile::Decompiler& d) { d.declare_function(kAt, "f", "uint16_t f(void)"); });
    says(c, "returnCONCAT11((char)uRam0082+-2,uRam0080);");
    // LDHX 82; LDX 80; LDA 81; STHX 84; RTS: H of the one, X of the other
    says(c_of({0x55, 0x82, 0xBE, 0x80, 0xB6, 0x81, 0x35, 0x84, 0x81}),
         "uRam0084=CONCAT11((char)((uint16_t)uRam0082>>8),(char)((uint16_t)uRam0080>>8));");
}

TEST(a_long_way_to_compare_ints) {
    // while (n < 1000) n = g(n);  with n on the stack
    const Code code{
        0xA7, 0xFE,                          // AIS #-2
        0x20, 9,                             // BRA test
        0x9E, 0xE6, 2, 0x9E, 0xEE, 1,        // LDA 2,SP; LDX 1,SP
        0xCD, 0x90, 0x00,                    // JSR 9000
        0x9E, 0xE7, 2, 0x9E, 0xEF, 1,        // test: STA 2,SP; STX 1,SP
        0xA0, 0xE8, 0x9F, 0xA2, 3,           // SUB #E8; TXA; SBC #3
        0x91, 0xEA,                          // BLT loop
        0xA7, 2,                             // AIS #2
        0x81,
    };
    const std::string c = c_of(code, [](decompile::Decompiler& d) {
        d.declare_function(kAt, "f", "void f(int16_t n)");
        d.declare_function(kOther, "g", "int16_t g(int16_t n)");
    });
    says(c, "1000");
    says(c, "=g(");
    does_not_say(c, "CARRY");
    does_not_say(c, "CONCAT");
}

TEST(registers_of_the_chip) {
    const std::string c = c_of({
        0xA6, 0x40, 0xAE, 0x1F, 0xBF, 0x23, 0xB7, 0x24,  // LDA #40; LDX #1F; STX 23; STA 24
        0x10, 0x01,                                      // BSET 0,1
        0x81,
    }, [](decompile::Decompiler& d) {
        for (const decompile::ChipRegister& each : kNamed) {
            d.declare_data(each.address, std::string(each.name), std::string(each.type()));
        }
    });
    says(c, "T1MOD=8000;");
    says(c, "PTB=");
    says(c, "|1");
}

TEST(a_routine_of_the_compilers_library) {
    const Code code{
        0x45, 0x02, 0x00,  // LDHX #200
        0xA6, 4,           // LDA #4
        0xCD, 0x90, 0x00,  // JSR 9000
        0x81,
    };
    const std::string c = c_of(code, [](decompile::Decompiler& d) {
        d.declare_data(0x200, "total", "uint32_t");
        d.declare_function(kOther, "shift", "library void shift(uint32_t *n, uint8_t by)");
    });
    says(c, "shift(&total,4);");
}

namespace {
// switch (a) with four cases, the last two the same. The routine at kOther ends with `end`.
std::map<uint16_t, Code> switching(uint8_t end) {
    return {{kAt, {
                 0xA1, 4,                                         // CMP #4
                 0x25, 1,                                         // BCS over
                 0x81,                                            // RTS
                 0xCD, 0x90, 0x00,                                // JSR 9000
                 0x80, 0x10, 0x80, 0x15, 0x80, 0x1A, 0x80, 0x1A,  // the table
                 0xA6, 0x11, 0xB7, 0x80, 0x81,                    // LDA #11; STA 80; RTS
                 0xA6, 0x22, 0xB7, 0x80, 0x81,
                 0xA6, 0x33, 0xB7, 0x80, 0x81,
             }},
            {kOther, {
                 0x8A, 0x88,                    // PULH; PULX: where the table is
                 0x48,                          // LSLA
                 0x89, 0x9E, 0xEB, 1,           // PSHX; ADD 1,SP
                 0x97, 0x86,                    // TAX; PULA
                 0x24, 5,                       // BCC over
                 0x8B, 0x86, 0x4C, 0x87, 0x8A,  // PSHH; PULA; INCA; PSHA; PULH
                 0xF6, 0xEE, 1, 0x87, 0x8A,     // over: LDA ,X; LDX 1,X; PSHA; PULH
                 end,
             }}};
}
constexpr uint8_t kJumpToX = 0xFC;
constexpr uint8_t kReturn = 0x81;
}  // namespace

TEST(a_switch_by_a_table_behind_the_call) {
    const decompile::Function f = function_of(switching(kJumpToX));
    says(f.c, "switch(");
    says(f.c, "case2:case3:");
    says(f.c, "=0x22;");
    // The check that a has a case is part of it, and the first place to stop
    CHECK(!f.statements.empty());
    CHECK_EQ(f.statements.at(0).code.first, uint32_t{kAt});
    CHECK_EQ(f.statements.at(0).code.last, uint32_t{kAt} + 3);
    CHECK(f.statements.at(0).start);
    const auto jump = std::ranges::find(f.statements, uint32_t{kAt} + 5, [](const decompile::Statement& s) { return s.code.first; });
    CHECK(jump != f.statements.end());
    CHECK_EQ(jump->line, f.statements.at(0).line);
    CHECK(!jump->start);
}

TEST(a_call_that_only_looks_like_a_switch) {
    does_not_say(function_of(switching(kReturn)).c, "switch(");
    auto without = switching(kJumpToX);
    without.erase(kOther);
    does_not_say(function_of(without).c, "switch(");
    auto first_only = switching(kJumpToX);
    first_only.at(kOther).at(2) = 0x9D;  // without the LSLA it is right for case 0 alone
    does_not_say(function_of(first_only).c, "switch(");
}

TEST(an_interrupt_saves_what_it_uses) {
    const std::string c = c_of({
        0x8B,                                // PSHH (the CPU saved the rest)
        0x45, 0x02, 0x00, 0x7C,              // LDHX #200; INC ,X
        0x8A, 0x80,                          // PULH; RTI
    });
    says(c, "voidfunc_0x8000(void)");
    says(c, "Ram0200=cRam0200+");
    does_not_say(c, "in_");
}

TEST(where_the_debugger_finds_an_argument) {
    const decompile::Function f = function_of({{kAt, {0xAB, 5, 0x24, 1, 0x5C, 0x81}}}, [](decompile::Decompiler& d) {
        d.declare_function(kAt, "f", "uint16_t f(uint16_t first)");
    });
    const auto first = std::ranges::find(f.locals, "first", &decompile::Local::name);
    CHECK(first != f.locals.end() && !first->holders.empty());
    CHECK(first->holders.at(0).registers == (std::vector<std::string>{"A", "X"}));  // the low part first
}

TEST(where_the_debugger_finds_a_word_on_the_stack) {
    // int n; g(&n); g(1); return n;
    const decompile::Function f = function_of({{kAt, {
        0xA7, 0xFE,                    // 0  AIS #-2
        0x95, 0x9F, 0x8B, 0x88,        // 2  TSX; TXA; PSHH; PULX
        0xCD, 0x90, 0x00,              // 6  JSR 9000
        0x9D, 0x9D,                    // 9
        0x87,                          // 11 PSHA
        0xA6, 1, 0x5F,                 // 12 LDA #1; CLRX
        0xCD, 0x90, 0x00,              // 15 JSR 9000
        0x86,                          // 18 PULA
        0x9E, 0xE6, 2, 0x9E, 0xEE, 1,  // 19 LDA 2,SP; LDX 1,SP
        0xA7, 2, 0x81,                 // 25 AIS #2; RTS
    }}}, [](decompile::Decompiler& d) { d.declare_function(kOther, "g", "void g(int16_t *n)"); });
    says(f.c, "g(&");
    // from the CPU's SP, at whose own address there is nothing
    const auto offset_at = [&f](uint16_t at) {
        std::string out;
        for (const decompile::Local& l : f.locals) {
            for (const decompile::Holder& h : l.holders) {
                if (h.stack == "SP" && std::ranges::any_of(h.code, [at](const decompile::Range& r) {
                        return r.first <= uint32_t{kAt} + at && uint32_t{kAt} + at <= r.last;
                    })) {
                    out += std::to_string(h.offset) + " ";
                }
            }
        }
        return out;
    };
    CHECK_EQ(offset_at(11), "1 ");
    CHECK_EQ(offset_at(15), "2 ");  // one byte was pushed
    CHECK_EQ(offset_at(18), "2 ");  // and the call took its own back off
    CHECK_EQ(offset_at(19), "1 ");
}

TEST(code_that_stops_short) {
    // JSR 9000, and the image ends in the middle of the next instruction
    const decompile::Function f = function_of({{kAt, {0xCD, 0x90, 0x00, 0xC6, 0x02}}});
    CHECK(!f.warnings.empty());
    Image nothing;
    hc08::Program program(kLanguage, nothing);
    CHECK_EQ(program.instruction(kAt).length, 0u);
    CHECK_EQ(program.instruction(0x12345).length, 0u);
    std::array<uint8_t, 2> two{};
    CHECK(!program.read(0xFFFF, two));
    hc08::Program end(kLanguage, image_of({{0xFFFE, {0x9D, 0xCC}}}));  // NOP; and one that would go on at 0
    CHECK_EQ(end.instruction(0xFFFE).length, 1u);
    CHECK_EQ(end.instruction(0xFFFF).length, 0u);
}

TEST(what_the_hardware_calls) {
    // JMP 9000; JMP 8000; JMP 9000, and something that is no JMP
    const hc08::Program program(kLanguage, image_of({{0xC000, {0xCC, 0x90, 0, 0xCC, 0x80, 0, 0xCC, 0x90, 0, 0x9D, 1, 2}}}));
    CHECK(jump_targets(program, 0xC000, 5) == (std::vector<uint32_t>{0x8000, 0x9000}));
}
