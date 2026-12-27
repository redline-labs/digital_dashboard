// The decompiler over the C166's lifter, on functions assembled here. What is asserted is what the C says, not how it is
// spaced: names of temporaries and types that nothing settles are the decompiler's to choose.
#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "c166/language.h"
#include "c166/program.h"
#include "mctest/test.h"

using namespace sim;

namespace {

constexpr uint32_t kAt = 0xC0'1000;
constexpr std::array<decompile::Range, 1> kRegisters{{{0xF000, 0xF1FF}}};
constexpr c166::LiftContext kPages{.dpp = {0, 0x304, 3, 3}, .near_page = 3, .ext_value = std::nullopt};
constexpr auto kPagePointers = c166::page_pointers(kPages);
constexpr decompile::Language kLanguage = c166::keil_language("test", kRegisters, kPagePointers);

std::string without_space(std::string text) {
    std::erase_if(text, [](char c) { return c == ' ' || c == '\n'; });
    return text;
}

using Callees = std::vector<decompile::Callee>;

// The function at kAt, with what `declare` says first; its C as it is printed.
template <class F>
decompile::Function printed(const std::vector<uint16_t>& words, F&& declare, const Callees& callees = {}) {
    c166::Program program(kLanguage, kPages,
                          [&words](uint32_t address, uint8_t& value) {
                              const uint32_t k = address - kAt;
                              if (address < kAt || k / 2 >= words.size()) {
                                  return false;
                              }
                              value = uint8_t(words[k / 2] >> (8 * (k & 1)));
                              return true;
                          });
    decompile::Decompiler decompiler(program);
    declare(decompiler);
    decompile::Function first = decompiler.decompile(kAt, callees);
    CHECK_EQ(decompiler.decompile(kAt, callees).c, first.c);  // it leaves nothing behind
    return first;
}
template <class F>
decompile::Function function_of(const std::vector<uint16_t>& words, F&& declare, const Callees& callees = {}) {
    decompile::Function f = printed(words, declare, callees);
    f.c = without_space(f.c);
    return f;
}
std::string c_of(const std::vector<uint16_t>& words, const std::map<uint32_t, std::string>& names = {}) {
    return function_of(words, [&names](decompile::Decompiler& d) {
               for (const auto& [address, name] : names) {
                   d.declare_function(address, name);
               }
           }).c;
}
// What `f` says when it refuses, or "" if it does not.
template <class F>
std::string refusal(F&& f) {
    try {
        f();
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "";
}
void says(const std::string& c, const std::string& what) {
    mctest::check(c.contains(what), "\"" + what + "\" in " + c);
}

}  // namespace

TEST(arguments_results_and_a_signed_comparison) {
    // max(r8, r9): MOV R4, R8; CMP R4, R9; JMPR cc_SGE, +1; MOV R4, R9; RETS
    const std::string c = c_of({0x48F0, 0x4940, 0x01DD, 0x49F0, 0x00DB}, {{kAt, "max"}});
    says(c, "int16_tmax(int16_tparam_1,int16_tparam_2)");
    says(c, "param_1<param_2");
    says(c, "returnparam_");
}

TEST(a_loop_over_a_far_pointer) {
    // MOVB RL4, #0; while (R10 != 0) { EXTP R9, #1; MOVB RL5, [R8+]; XORB RL4, RL5; SUB R10, #1 }; RETS
    const std::string c = c_of({0x08E1, 0x040D, 0x49DC, 0xA899, 0x8A51, 0xA128, 0xA048, 0xFA3D, 0x00DB});
    says(c, "uint8_t*param_1");
    says(c, "^*");
    says(c, "for(");
    CHECK(!c.contains("segment"));
}

TEST(a_variable_a_register_and_what_is_volatile) {
    // MOV R4, 885Ch; ADD R4, #3E8h; MOV 8866h, R4; MOV F0C0h, R4; MOV F0C0h, ZEROS; RETS
    const std::string c = c_of({0xF4F2, 0x885C, 0xF406, 0x03E8, 0xF4F6, 0x8866, 0xF4F6, 0xF0C0, 0x8EF6, 0xF0C0, 0x00DB});
    says(c, "Ram0000c85c+1000");
    says(c, "0000c866=");
    says(c, "Ram0000f0c0=0;");  // and the store before it is still there
    CHECK_EQ(std::ranges::count(c, '='), 3);
}

TEST(a_saved_register_and_a_call) {
    // PUSH R13; MOV R13, R8; CALLS helper; ADD R4, R13; POP R13; RETS
    const std::string c = c_of({0xFDEC, 0xD8F0, 0xC0DA, 0x2000, 0x4D00, 0xFDFC, 0x00DB}, {{0xC0'2000, "helper"}});
    says(c, "helper(");
    says(c, "+param_1;");
    CHECK(!c.contains("r13") && !c.contains("0x0028"));  // saving it is not something the function does
}

TEST(an_instruction_nobody_has_described_is_marked) {
    // PUSH PSW; RETS
    says(c_of({0x88EC, 0x00DB}), "halt_unimplemented()");
}

TEST(a_product_divided_is_one_expression) {
    // r8 * r9 / 1000, in 32 bits: MULU R8, R9; MOV R5, #3E8h; DIVLU R5; MOV R4, MDL; RETS
    const std::string c = c_of({0x891B, 0xF5E6, 0x03E8, 0x557B, 0xF4F2, 0xFE0E, 0x00DB});
    says(c, "(uint32_t)param_1*(uint32_t)param_2");
    says(c, "/1000");
}

TEST(a_field_taken_out_of_a_word) {
    // MOV R4, R8; SHR R4, #4; AND R4, #Fh; RETS
    says(c_of({0x48F0, 0x447C, 0xF466, 0x000F, 0x00DB}), "param_1>>4&0xf");
}

TEST(a_table_of_jumps_is_a_switch) {
    // if (R8 < 4) jump into a table of four JMPRs at 1010h, each to a MOV R4, #k; RETS
    const std::string c = c_of({0xF846, 0x0004, 0x119D, 0x48F0, 0x145C, 0xF406, 0x1010, 0x049C, 0x030D, 0x040D, 0x050D,
                                0x060D, 0x54E0, 0x00DB, 0x34E0, 0x00DB, 0x74E0, 0x00DB, 0x24E0, 0x00DB, 0x94E0, 0x00DB});
    says(c, "switch(");
    for (const char* const result : {"return5;", "return3;", "return7;", "return2;", "return9;"}) {
        says(c, result);
    }
}

TEST(interrupts_are_disabled_around_what_they_are_disabled_around) {
    // BCLR PSW.11; MOV 8866h, R8; BSET PSW.11; SRVWDT; RETS
    const std::string c = c_of({0x88BE, 0xF8F6, 0x8866, 0x88BF, 0x58A7, 0xA7A7, 0x00DB});
    const size_t off = c.find("disable_interrupts()");
    const size_t store = c.find("0000c866=");
    const size_t on = c.find("enable_interrupts()", store);
    CHECK(off < store && store < on && on < c.find("service_watchdog()"));
}

TEST(a_bit_tested_and_cleared) {
    // JBC R8.3, +2; MOV R4, #1; RETS; MOV R4, R8; RETS
    const std::string c = c_of({0xF8AA, 0x3002, 0x14E0, 0x00DB, 0x48F0, 0x00DB});
    says(c, "param_1&8)");
    says(c, "param_1&0xfff7");
}

TEST(a_pointer_half_in_the_last_register_and_half_on_the_stack) {
    // MOV R5, [R0]; EXTP R5, #1; MOV R4, [R12]; RETS
    const std::string c = function_of({0x50A8, 0x45DC, 0x4CA8, 0x00DB}, [](decompile::Decompiler& d) {
                              d.declare_function(kAt, "f", "uint16_t f(uint16_t a, uint16_t b, uint16_t c, uint16_t d, uint16_t *p)");
                          }).c;
    says(c, "p;}");
    CHECK(!c.contains("in_") && !c.contains("CONCAT"));
}

TEST(arguments_on_the_stack) {
    // MOV R4, [R0]; ADD R4, [R0 + #2] by way of R5; and [R0 + #4], a long's upper half at #6 left alone; RETS
    const std::string c = function_of({0x40A8, 0x50D4, 0x0002, 0x4500, 0x50D4, 0x0004, 0x4500, 0x00DB}, [](decompile::Decompiler& d) {
                              d.declare_function(kAt, "f", "uint16_t f(uint16_t a, uint16_t b, uint16_t c, uint16_t d, "
                                                           "uint16_t e, uint16_t x, uint16_t y, uint32_t z)");
                          }).c;
    says(c, "x");
    says(c, "+y");
    says(c, "int16_t)z");
    CHECK(!c.contains("register0x") && !c.contains("in_stack"));
}

TEST(a_far_pointer_that_is_a_constant_is_an_address) {
    // MOV R8, #C2Ah; MOV R9, #3; CALLS helper; RETS
    const std::vector<uint16_t> words{0xF8E6, 0x0C2A, 0x39E0, 0xC0DA, 0x2000, 0x00DB};
    const auto helper = [](decompile::Decompiler& d) { d.declare_function(0xC0'2000, "helper", "void helper(uint16_t *p)"); };
    const decompile::Function f = function_of(words, helper);
    says(f.c, "helper(&uRam0000cc2a)");
    const decompile::Reference address{decompile::Reference::Kind::Address, 0xC0'1006, 0xCC2A};
    CHECK(std::ranges::any_of(f.references, [&](const auto& r) { return r.kind == address.kind && r.to == address.to; }));
    says(function_of(words, [&](decompile::Decompiler& d) {
             helper(d);
             d.declare_data(0xCC2A, "speed", "uint16_t");
         }).c, "helper(&speed)");
}

TEST(a_reference_is_from_the_instruction_that_makes_it) {
    using Kind = decompile::Reference::Kind;
    // MOV R4, 8C2Ah; NOP; CMP R4, #5; JMPR cc_NZ, +2; MOV 8C2Ch, R4; RETS: the C has the load where the comparison is
    const decompile::Function f =
        function_of({0xF4F2, 0x8C2A, 0x00CC, 0x4548, 0x023D, 0xF4F6, 0x8C2C, 0x00DB}, [](decompile::Decompiler&) {});
    const std::vector<decompile::Reference> expected{{Kind::Read, kAt, 0xCC2A}, {Kind::Write, kAt + 10, 0xCC2C}};
    CHECK(f.references == expected);
    // MOV R4, 8C2Ah; MOVB RL5, RH4; MOVB 8C30h, RL5; RETS: one read of a word, though a byte of it is used
    const decompile::Function byte =
        function_of({0xF4F2, 0x8C2A, 0xA9F1, 0xFAF7, 0x8C30, 0x00DB}, [](decompile::Decompiler&) {});
    const std::vector<decompile::Reference> whole{{Kind::Read, kAt, 0xCC2A}, {Kind::Write, kAt + 6, 0xCC30}};
    CHECK(byte.references == whole);
}

TEST(a_far_pointer_whose_offset_moves_still_points_into_its_struct) {
    // EXTP R9, #1; MOV R5, [R8]; MOV 8866h, R5; ADD R8, #2; MOV R6, #64h; EXTP R9, #1; MOV [R8], R6; RETS
    const std::string c = function_of({0x49DC, 0x58A8, 0xF5F6, 0x8866, 0x8208, 0xF6E6, 0x0064, 0x49DC, 0x68B8, 0x00DB},
                                      [](decompile::Decompiler& d) {
                                          d.add_types({{"pair_t", "struct pair_t { uint16_t low; uint16_t high; };"}});
                                          d.declare_function(kAt, "f", "void f(pair_t *p)");
                                      }).c;
    says(c, "->high=100;");
}

TEST(what_was_decompiled_before_makes_no_difference) {
    // helper(30C2Ah), as above; and at 1010h, MOV 8C2Ah, R8; RETS
    const std::vector<uint16_t> words{0xF8E6, 0x0C2A, 0x39E0, 0xC0DA, 0x2000, 0x00DB, 0, 0, 0xF8F6, 0x8C2A, 0x00DB};
    const auto helper = [](decompile::Decompiler& d) { d.declare_function(0xC0'2000, "helper", "void helper(uint32_t *p)"); };
    const std::string alone = function_of(words, helper).c;
    CHECK_EQ(function_of(words, [&](decompile::Decompiler& d) {
                 helper(d);
                 d.decompile(kAt + 0x10);  // to it, there is a word at CC2Ah
             }).c, alone);
}

TEST(a_librarys_arguments_are_where_the_library_has_them) {
    // MOV R4, R8; MOV R5, R9; MOV R6, R10; MOV R7, R11; CALLS subtract; RETS
    const std::string c = function_of({0x48F0, 0x59F0, 0x6AF0, 0x7BF0, 0xC0DA, 0x2000, 0x00DB}, [](decompile::Decompiler& d) {
                              d.declare_function(0xC0'2000, "subtract", "library float subtract(float a, float b)");
                              d.declare_function(kAt, "f", "float f(float a, float b)");
                          }).c;
    says(c, "=subtract(a,b);");
}

TEST(what_a_function_is_expected_to_take_is_for_its_callers) {
    // CALLS callee; RETS; callee: MOV R4, R8; RETS
    const std::vector<uint16_t> words{0xC0DA, 0x1006, 0x00DB, 0x48F0, 0x00DB};
    constexpr uint32_t kCallee = kAt + 6;
    const auto declare = [&](decompile::Decompiler& d) { d.declare_function(kCallee, "callee"); };
    const auto two = Callees{{.address = kCallee, .parameters = {{"uint16_t", "uint16_t"}}}};
    const std::string unknown = function_of(words, declare).c;
    says(unknown, "callee()");
    says(function_of(words, declare, two).c, "callee(param_1,param_2)");
    function_of(words, [&](decompile::Decompiler& d) {
        declare(d);
        const decompile::Function callee = d.decompile(kCallee);
        CHECK_EQ(callee.parameters.size(), size_t(1));
        CHECK_EQ(d.decompile(kCallee, two).c, callee.c);  // its own code still decides what its own C says
        d.decompile(kAt, two);
        CHECK_EQ(d.decompile(kCallee).c, callee.c);
        CHECK_EQ(without_space(d.decompile(kAt).c), unknown);  // nor is it remembered
    });
    // and a prototype is not a guess to be replaced
    function_of(words, [&](decompile::Decompiler& d) {
        d.declare_function(kCallee, "callee", "void callee(void)");
        const std::string with = without_space(d.decompile(kAt).c);
        says(with, "callee()");
        says(refusal([&] { d.decompile(kAt, two); }), "has a prototype");
        CHECK_EQ(without_space(d.decompile(kAt).c), with);
    });
}

TEST(what_a_call_leaves_alone) {
    // MOV R7, R8; CALLS callee; MOV R4, R7; RETS; callee: MOV R4, R9; MOVB RL5, #1; RETS
    const std::vector<uint16_t> words{0x78F0, 0xC0DA, 0x100A, 0x47F0, 0x00DB, 0x49F0, 0x1AE1, 0x00DB};
    constexpr uint32_t kCallee = kAt + 10;
    const auto nothing = [](decompile::Decompiler&) {};
    Callees known{{.address = kCallee}};
    says(function_of(words, nothing, known).c, "extraout_r7");
    function_of(words, [&](decompile::Decompiler& d) {
        const decompile::Function callee = d.decompile(kCallee);
        CHECK(std::ranges::contains(callee.kept, "r7") && std::ranges::contains(callee.kept, "r9"));
        CHECK(!std::ranges::contains(callee.kept, "r4") && !std::ranges::contains(callee.kept, "r5"));  // a byte of it
        known.front().kept = callee.kept;
        CHECK_EQ(d.decompile(kCallee, known).c, callee.c);  // to itself, r9 is a parameter as before
        d.declare_function(kCallee, "callee");
        says(d.decompile(kAt, known).c, "return param_1;");
        says(d.decompile(kAt).c, "extraout_r7");  // and it is not remembered
    });
    says(function_of(words, nothing).c, "extraout_r7");
    says(function_of(words, nothing, known).c, "returnparam_1;");
    const auto no_arguments = [](decompile::Decompiler& d) {
        d.declare_function(kCallee, "", "void callee(void)");
    };
    says(function_of(words, no_arguments, known).c,
         "returnparam_1;");
    // CALLI cc_UC, [R8]; RETS
    CHECK(function_of({0x08AB, 0x00DB}, [](decompile::Decompiler&) {}).kept.empty());
}

TEST(the_page_pointers_are_known_and_a_number_is_no_address) {
    says(c_of({0xF4F2, 0xFE04, 0x00DB}), "return3;");  // MOV R4, DPP2; RETS
    // MOV R4, #FE70h; MOV 8C2Ah, R4; RETS
    says(function_of({0xF4E6, 0xFE70, 0xF4F6, 0x8C2A, 0x00DB}, [](decompile::Decompiler& d) {
             d.declare_data(0xCC2A, "setting", "int16_t");
             d.declare_data(0xFE70, "a_register", "uint16_t");
         }).c, "setting=-400;");
}

TEST(types_in_any_order_and_a_field_by_its_name) {
    // MOV R4, 885Eh; RETS
    const std::string c = function_of({0xF4F2, 0x885E, 0x00DB}, [](decompile::Decompiler& d) {
                              d.add_types({{"both_t", "struct both_t { pair_t one; pair_t two; };"},
                                           {"pair_t", "struct pair_t { uint16_t low; uint16_t high; };"}});
                              CHECK_EQ(d.size_of("both_t"), 8U);
                              d.declare_data(0xC85C, "both", "both_t");
                          }).c;
    says(c, "both.one.high");
}

TEST(what_cannot_be_declared_says_why) {
    function_of({0x00DB}, [](decompile::Decompiler& d) {
        CHECK(refusal([&] { d.add_types({{"a_t", "struct a_t { missing_t x; };"}}); }).contains("a_t"));
        CHECK(refusal([&] { d.add_types({{"a_t", "struct b_t { uint16_t x; };"}}); }).contains("something else"));
        CHECK(refusal([&] { d.declare_function(0xC0'2000, "g", "void g(missing_t x)"); }) != "");
        d.declare_data(0xC85C, "first", "uint16_t[4]");
        CHECK(refusal([&] { d.declare_data(0xC860, "second", "uint16_t"); }).contains("overlap first"));
        for (const char* const place : {"", "register", "register:8", "register:8@:2", "hash:12:2", "ram:8:2", "stack:8:0", "stack:x:2"}) {
            CHECK(refusal([&] { d.name_local(kAt, place, "n", ""); }).contains("not a local variable's place"));
        }
        CHECK(refusal([&] { d.name_local(kAt, "register:8:2", "n", "uint32_t"); }).contains("4 bytes"));
    });
}

TEST(no_code_is_an_error_and_not_a_crash) {
    c166::Program program(kLanguage, {}, [](uint32_t, uint8_t&) { return false; });
    decompile::Decompiler decompiler(program);
    std::string c;
    try {
        c = decompiler.decompile(0x1000).c;
    } catch (const std::runtime_error&) {
        return;
    }
    says(c, "halt_baddata()");
}

namespace {
constexpr auto kNothing = [](decompile::Decompiler&) {};

// The code of the statements that print `text`, each "first-last" from the function's start, "~" behind one that is no
// place to stop.
std::string code_of(const decompile::Function& f, const std::string& text) {
    std::vector<std::string> lines{""};
    for (const char c : f.c) {
        if (c == '\n') {
            lines.emplace_back();
        } else {
            lines.back() += c;
        }
    }
    std::string out;
    for (const decompile::Statement& s : f.statements) {
        if (lines.at(s.line - 1).contains(text)) {
            out += (out.empty() ? "" : " ") + std::to_string(s.code.first - kAt) + "-" + std::to_string(s.code.last - kAt) +
                   (s.start ? "" : "~");
        }
    }
    return out;
}
// Where a variable is at an instruction: "r8", "r8 r9", "r0+2", or "".
std::string place_of(const decompile::Function& f, const std::string& name, uint32_t at) {
    std::string out;
    for (const decompile::Local& l : f.locals) {
        for (const decompile::Holder& h : l.holders) {
            if (l.name != name || !std::ranges::any_of(h.code, [at](const decompile::Range& r) {
                    return r.first <= kAt + at && kAt + at <= r.last;
                })) {
                continue;
            }
            out += out.empty() ? "" : ", ";
            for (const std::string& r : h.registers) {
                out += (r == h.registers.front() ? "" : " ") + r;
            }
            if (!h.stack.empty()) {
                out += h.stack + "+" + std::to_string(h.offset);
            }
        }
    }
    return out;
}
}  // namespace

TEST(a_line_ends_where_its_value_is_stored) {
    // MOV R4, 885Ch; ADD R4, #3E8h; MOV 8866h, R4; RETS
    const decompile::Function f = printed({0xF4F2, 0x885C, 0xF406, 0x03E8, 0xF4F6, 0x8866, 0x00DB}, [](decompile::Decompiler& d) {
        d.declare_data(0xC85C, "in", "uint16_t");
        d.declare_data(0xC866, "out", "uint16_t");
    });
    CHECK_EQ(code_of(f, "out = in + 1000;"), "0-11");
    CHECK_EQ(code_of(f, "return;"), "12-13");
}

TEST(a_line_ends_at_the_store_also_when_the_value_is_used_again) {
    // MOV R4, 8866h; SUB R4, #1; MOV 8866h, R4; CMP R4, #0; JMPR cc_Z, end; MOV 8868h, R8; end: RETS
    const decompile::Function f = printed({0xF4F2, 0x8866, 0xF426, 0x0001, 0xF4F6, 0x8866, 0x4048, 0x022D, 0xF8F6, 0x8868, 0x00DB},
                                          [](decompile::Decompiler& d) { d.declare_data(0xC866, "left", "uint16_t"); });
    CHECK_EQ(code_of(f, "left = left - 1;"), "0-11");  // not 0-7, where it is only worked out
    CHECK_EQ(code_of(f, "if (left != 0)"), "12-15");
}

TEST(a_condition_in_two_parts_is_one_place_to_stop) {
    // CMP R8, #0; JMPR cc_Z, end; CMP R9, #0; JMPR cc_Z, end; MOV 8866h, R8; end: RETS
    const decompile::Function f = printed({0x8048, 0x042D, 0x9048, 0x022D, 0xF8F6, 0x8866, 0x00DB}, kNothing);
    CHECK_EQ(code_of(f, "&&"), "0-3 4-7~");
    CHECK_EQ(code_of(f, " = param_1;"), "8-11");
    CHECK_EQ(code_of(f, "return;"), "12-13");
}

TEST(a_variable_is_followed_into_another_register) {
    // PUSH R13; MOV R13, R8; CALLS helper; ADD R4, R13; POP R13; RETS
    const decompile::Function f = printed({0xFDEC, 0xD8F0, 0xC0DA, 0x2000, 0x4D00, 0xFDFC, 0x00DB}, kNothing);
    CHECK_EQ(place_of(f, "param_1", 0), "r8");
    CHECK_EQ(place_of(f, "param_1", 4), "r8");
    CHECK_EQ(place_of(f, "param_1", 8), "r13");   // the call may have changed r8
    CHECK_EQ(place_of(f, "param_1", 10), "r13");
    CHECK_EQ(place_of(f, "param_1", 12), "");     // r13 is the caller's again
}

TEST(a_register_with_the_value_from_before_does_not_hold_the_variable) {
    // MOV R10, R8; CMP R10, R9; JMPR cc_SGE, +1; MOV R10, R9; MOV R4, R10; RETS
    const decompile::Function f = printed({0xA8F0, 0xA940, 0x01DD, 0xA9F0, 0x4AF0, 0x00DB}, kNothing);
    says(f.c, "param_1 = param_2;");
    CHECK_EQ(place_of(f, "param_1", 2), "r8");
    CHECK_EQ(place_of(f, "param_1", 8), "r10");  // r8 has the first one still
    CHECK_EQ(place_of(f, "param_2", 8), "r9");
}

TEST(a_value_in_two_registers_has_the_low_one_first) {
    // CALLS helper; MOV 8866h, R4; MOV 8868h, R5; RETS
    const decompile::Function f = printed({0xC0DA, 0x2000, 0xF4F6, 0x8866, 0xF5F6, 0x8868, 0x00DB}, [](decompile::Decompiler& d) {
        d.declare_function(0xC0'2000, "helper", "uint32_t helper(void)");
        d.declare_data(0xC866, "low", "uint16_t");
        d.declare_data(0xC868, "high", "uint16_t");
    });
    CHECK_EQ(f.locals.size(), 1U);
    CHECK_EQ(place_of(f, f.locals.at(0).name, 0), "");
    CHECK_EQ(place_of(f, f.locals.at(0).name, 4), "r4 r5");
}

TEST(a_variable_on_the_stack_moves_with_the_pointer) {
    // SUB R0, #2; MOV [R0], R8; MOV R8, R0; CALLS helper; MOV R4, [R0]; ADD R0, #2; RETS
    const decompile::Function f = printed({0x0228, 0x80B8, 0x80F0, 0xC0DA, 0x2000, 0x40A8, 0x0208, 0x00DB}, kNothing);
    const auto it = std::ranges::find_if(f.locals, [](const decompile::Local& l) { return l.place.starts_with("stack"); });
    CHECK(it != f.locals.end());
    if (it != f.locals.end()) {
        CHECK_EQ(place_of(f, it->name, 0), "r0+-2");
        CHECK_EQ(place_of(f, it->name, 4), "r0+0");
        CHECK_EQ(place_of(f, it->name, 14), "r0+-2");
    }
}

TEST(what_a_type_is_made_of) {
    function_of({0x00DB}, [](decompile::Decompiler& d) {
        using Kind = decompile::Type::Kind;
        d.add_types({{"pair_t", "struct pair_t { uint8_t low; int16_t list[3]; };"}, {"MODE", "enum MODE { OFF = 0, ON = 4 };"}});
        const decompile::Type pair = d.describe("pair_t");
        CHECK(pair.kind == Kind::Struct && pair.members.size() == 2);
        CHECK_EQ(pair.members.at(1).name, "list");
        CHECK_EQ(pair.members.at(1).offset, 2U);
        const decompile::Type list = d.describe(pair.members.at(1).type);
        CHECK(list.kind == Kind::Array && list.count == 3 && list.of == "int16_t");
        CHECK(d.describe("int16_t").kind == Kind::Signed);
        const decompile::Type mode = d.describe("MODE");
        CHECK(mode.kind == Kind::Enum && mode.values.size() == 2);
        const decompile::Type pointer = d.describe("pair_t *");
        CHECK(pointer.kind == Kind::Pointer && pointer.of == "pair_t");
        CHECK(refusal([&] { (void)d.describe("missing_t"); }) != "");
    });
}
