// The decompiler over the ARMv7's lifter, on ARM and Thumb functions as compilers write them (assembled by clang). What
// is asserted is what the C says, not how it is spaced: names of temporaries and types that nothing settles are the
// decompiler's to choose.
#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "armv7/language.h"
#include "armv7/program.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::armv7;

namespace {

constexpr uint32_t kAt = 0x10000;
constexpr uint32_t kOther = 0x10800;
constexpr std::array<decompile::Range, 1> kIo{{{0xE0000000, 0xFFFFFFFF}}};
constexpr std::array<decompile::ChipRegister, 1> kNamed{{{"UART_SR", 0xE000002C, 4}}};
constexpr decompile::Language kLanguage = aapcs_language("test", {kIo, kNamed, {0x10000, 0x3FFFFFFF}});

using Code = std::vector<uint32_t>;
using Declare = std::function<void(decompile::Decompiler&)>;
using Kind = decompile::Reference::Kind;

constexpr uint32_t kArm = kAt, kThumb = kAt + 1;           // pointers to the function
constexpr uint32_t kArmReturn = 0xE12FFF1E, kThumbReturn = 0x47704770;  // bx lr (twice)

// Words from kAt, and a function at kOther that returns at once.
armv7::Program program_of(Code code, uint32_t other = kArmReturn) {
    code.resize((kOther - kAt) / 4);
    code.push_back(other);
    std::vector<uint8_t> bytes;
    for (const uint32_t word : code) {
        for (int k = 0; k < 4; k++) {
            bytes.push_back(uint8_t(word >> (8 * k)));
        }
    }
    return {kLanguage, kAt, std::move(bytes)};
}

// The function that `pointer` is to, with what `declare` says first; its C without spaces.
decompile::Function function_of(uint32_t pointer, const Code& code, const Declare& declare = {},
                                uint32_t other = kArmReturn) {
    armv7::Program program = program_of(code, other);
    decompile::Decompiler decompiler(program);
    if (declare) {
        declare(decompiler);
    }
    decompile::Function f = decompiler.decompile(pointer);
    CHECK_EQ(decompiler.decompile(pointer).c, f.c);  // it leaves nothing behind
    std::erase_if(f.c, [](char c) { return c == ' ' || c == '\n'; });
    return f;
}
std::string c_of(uint32_t pointer, const Code& code, const Declare& declare = {}) {
    return function_of(pointer, code, declare).c;
}
Declare is(const std::string& f, const std::string& g = "") {
    return [=](decompile::Decompiler& d) {
        d.declare_function(kAt, "f", f);
        if (!g.empty()) {
            d.declare_function(kOther, "g", g);
        }
    };
}
void says(const std::string& c, const std::string& what) {
    mctest::check(c.contains(what), "\"" + what + "\" in " + c);
}
void does_not_say(const std::string& c, const std::string& what) {
    mctest::check(!c.contains(what), "no \"" + what + "\" in " + c);
}

}  // namespace

TEST(arguments_results_and_a_signed_comparison) {
    // cmp r0, r1; movlt r0, r1; bx lr
    const std::string c = c_of(kArm, {0xE1500001, 0xB1A00001, 0xE12FFF1E});
    says(c, "(int32_tparam_1,int32_tparam_2)");
    says(c, "if(param_1<param_2){param_1=param_2;}returnparam_1;");
}

TEST(arguments_on_the_stack) {
    // ldr r3, [sp]; ldr r2, [sp, #4]; add r0, r0, r3; sub r0, r0, r2; bx lr
    const std::string c = c_of(kArm, {0xE59D3000, 0xE59D2004, 0xE0800003, 0xE0400002, 0xE12FFF1E},
                               is("int32_t f(int32_t a, int32_t b, int32_t c, int32_t d, int32_t e, int32_t h)"));
    says(c, "return(a+e)-h;");
    does_not_say(c, "tack");
}

TEST(arguments_on_the_stack_for_another_function) {
    const std::string c = c_of(kArm, {
        0xE92D4800, 0xE24DD008, 0xE3A03006, 0xE58D3004,  // push {r11, lr}; sub sp, sp, #8; mov r3, #6; str r3, [sp, #4]
        0xE3A03005, 0xE58D3000, 0xE3A00001, 0xE3A01002,  // mov r3, #5; str r3, [sp]; mov r0, #1; mov r1, #2
        0xE3A02003, 0xE3A03004, 0xEB0001F4, 0xE28DD008,  // mov r2, #3; mov r3, #4; bl g; add sp, sp, #8
        0xE8BD8800,                                      // pop {r11, pc}
    }, is("void f(void)", "void g(int32_t a, int32_t b, int32_t c, int32_t d, int32_t e, int32_t h)"));
    says(c, "g(1,2,3,4,5,6);return;");
    does_not_say(c, "tack");
}

TEST(a_long_long_in_two_registers) {
    // adds r0, r0, r2; adc r1, r1, r3; bx lr
    says(c_of(kArm, {0xE0900002, 0xE0A11003, 0xE12FFF1E}, is("int64_t f(int64_t a, int64_t b)")), "returna+b;");
    // push {r4, lr}; mov r2, #3; bl g; adds r0, r0, #1; adc r1, r1, #0; pop {r4, pc}
    const std::string c = c_of(kArm, {0xE92D4010, 0xE3A02003, 0xEB0001FC, 0xE2900001, 0xE2A11000, 0xE8BD8010},
                               is("int64_t f(int64_t a)", "int64_t g(int64_t a, int32_t b)"));
    says(c, "=g(a,3);");
    says(c, "+1;");
}

TEST(a_division_by_a_constant) {
    // movw r2, #0xCCCD; movt r2, #0xCCCC; umull r3, r2, r2, r0; lsr r0, r2, #3; bx lr
    says(c_of(kArm, {0xE30C2CCD, 0xE34C2CCC, 0xE0823092, 0xE1A001A2, 0xE12FFF1E}, is("uint32_t f(uint32_t a)")),
         "returna/10;");
}

TEST(a_loop_over_a_list) {
    // mov r3, #0; 1: cmp r0, #0; ldrne r2, [r0, #4]; addne r3, r3, r2; ldrne r0, [r0]; bne 1b; mov r0, r3; bx lr
    const std::string c = c_of(
        kArm, {0xE3A03000, 0xE3500000, 0x15902004, 0x10833002, 0x15900000, 0x1AFFFFFA, 0xE1A00003,
                                      0xE12FFF1E}, [](decompile::Decompiler& d) {
        d.add_types({{"node", "struct node { struct node *next; int32_t value; };"}});
        d.declare_function(kAt, "f", "int32_t f(node *n)");
    });
    says(c, "for(;n!=(node*)0x0;n=n->next)");
    says(c, "+n->value;");
}

TEST(a_return_in_the_middle) {
    // push {r4, lr}; movs r4, r0; popeq {r4, pc}; 1: mov r0, r4; bl g; subs r4, r4, #1; bne 1b; pop {r4, pc}
    const std::string c = c_of(
        kArm, {0xE92D4010, 0xE1B04000, 0x08BD8010, 0xE1A00004, 0xEB0001FA, 0xE2544001, 0x1AFFFFFB,
                                      0xE8BD8010});
    says(c, "if(param_1==0){return;}do{func_0x00010800(param_1);");
    says(c, "while(param_1!=0);return;");
}

TEST(an_it_block) {
    // cmp r0, r1; ite ge; subge r0, r0, r1; sublt r0, r1, r0; bx lr
    const std::string c = c_of(kThumb, {0xBFAC4288, 0x1A081A40, 0xBF004770});
    says(c, "if(param_1<param_2){param_1=param_2-param_1;}else{param_1=param_1-param_2;}");
}

TEST(an_it_block_of_long_instructions) {
    // cmp r0, r1; ite ge; addge.w r0, r0, #0x100; lsllt r0, r0, #1; bx lr
    const Code code{0xBFAC4288, 0x7080F500, 0x47700040};
    says(c_of(kThumb, code), "if(param_1<param_2){param_1=param_1<<1;}else{param_1=param_1+0x100;}");

    // the conditions are of what follows the IT, not of a function that starts there
    armv7::Program program = program_of(code);
    const auto size_at = [&](uint32_t at) { return program.instruction(at).meaning->ops().size(); };
    program.enter(kThumb + 4);
    const size_t alone = size_at(kAt + 4);
    program.enter(kThumb);
    size_at(kAt + 2);
    CHECK(size_at(kAt + 4) > alone);
    program.enter(kThumb + 4);
    CHECK_EQ(size_at(kAt + 4), alone);
}

TEST(two_registers_that_were_read_as_one_and_are_not_any_more) {
    // Ghidra by itself follows a null pointer here. 1: blx r3; 2: strh r7, [r4, #18]; 3: beq 1b; 4: beq 3b;
    // ldrb r0, [r4, #7]; cmp r0, #5; beq 4b; ldr r1, [r4, #8]; bmi 4b; b 2b
    says(c_of(kThumb, {0x82674798, 0xD0FDD0FC, 0x280579E0, 0x68A1D0FB, 0xE7F6D4F9}), "(*param_4)(param_1);");
}

TEST(a_switch_by_a_table_beside_the_code) {
    const auto chooses = [](const decompile::Function& f) {
        says(f.c, "case0:return0xb;case1:return7;case2:return0xd;");
        says(f.c, "default:return0;");
        CHECK(f.warnings.empty());
    };
    // cmp r0, #3; ldrls pc, [pc, r0, lsl #2]; b default; four addresses; nop; four times: mov r0, #N; bx lr
    chooses(function_of(kArm, {0xE3500003, 0x979FF100, 0xEA00000C, 0x00010020, 0x00010028, 0x00010030, 0x00010038,
                               0xE320F000, 0xE3A0000B, 0xE12FFF1E, 0xE3A00007, 0xE12FFF1E, 0xE3A0000D, 0xE12FFF1E,
                               0xE3A00005, 0xE12FFF1E, 0xE3A00000, 0xE12FFF1E}));
    // cmp r0, #3; bhi default; tbb [pc, r0]; four distances; and the same
    chooses(function_of(kThumb, {0xD80B2803, 0xF000E8DF, 0x08060402, 0x4770200B, 0x47702007, 0x4770200D, 0x47702005,
                                 0x47702000}));
    // cmp r0, #2; bhi default; adr r3, 1f; ldr.w pc, [r3, r0, lsl #2]; nop; 1: three pointers to Thumb code, odd; ...
    chooses(function_of(kThumb, {0xD80F2802, 0xF853A301, 0xBF00F020, 0x00010019, 0x0001001D, 0x00010021, 0x4770200B,
                                 0x47702007, 0x4770200D, 0x47702000}));
}

TEST(calls_that_only_a_table_leads_to) {
    // push {r4, lr}; cmp r0, #1; ldrls pc, [pc, r0, lsl #2]; b 3f; .word 1f, 2f; 1: bl g; pop {r4, pc}
    // 2: mov r0, #7; bl g; 3: pop {r4, pc}
    armv7::Program program = program_of({0xE92D4010, 0xE3500001, 0x979FF100, 0xEA000005, 0x00010018, 0x00010020,
                                         0xEB0001F8, 0xE8BD8010, 0xE3A00007, 0xEB0001F5, 0xE8BD8010});
    decompile::Decompiler decompiler(program);
    const auto found = decompiler.decompile(kArm, {}, decompile::Decompiler::Extent::Calls).references;
    const std::vector<decompile::Reference> both{{Kind::Call, kAt + 0x18, kOther}, {Kind::Call, kAt + 0x24, kOther}};
    CHECK(found == both);
}

TEST(a_constant_beside_the_code) {
    // ldr r1, 1f; ldr r0, [r1, r0, lsl #2]; bx lr; 1: .word 0x20000100
    says(c_of(kArm, {0xE59F1004, 0xE7910100, 0xE12FFF1E, 0x20000100}, [](decompile::Decompiler& d) {
             d.declare_data(0x20000100, "table", "int32_t[8]");
         }), "returntable[param_1];");
    // nop; ldr r0, 1f; bx lr; nop; 1: .word: from where the instruction is, rounded down
    says(c_of(kThumb, {0x4801BF00, 0xBF004770, 0x01234567}), "return0x1234567;");
}

TEST(a_function_as_an_argument) {
    // movw r0, #0x0800; movt r0, #1; push {r4, lr}; bl g; pop {r4, pc}
    const Code code{0xE3000800, 0xE3400001, 0xE92D4010, 0xEB0001FB, 0xE8BD8010};
    const auto known = [](decompile::Decompiler& d) {
        d.expect_functions(std::make_shared<std::set<uint32_t>>(std::set{kAt, kOther + 0x100}));
    };
    says(c_of(kArm, code, known), "func_0x00010800(");
    const Code other{0xE3000900, 0xE3400001, 0xE92D4010, 0xEB0001FB, 0xE8BD8010};  // of one that nobody here calls
    says(c_of(kArm, other, known), "func_0x00010800(func_0x00010900);");
    says(c_of(kArm, other), "func_0x00010800(0x10900);");
}

TEST(a_call_through_a_constant) {
    // push {r4, lr}; movw r3, #0x0800 (or 801); mov r0, #5; movt r3, #1; blx r3; add r0, r0, #1; pop {r4, pc}
    for (const bool thumb : {false, true}) {
        const Code code{0xE92D4010, thumb ? 0xE3003801 : 0xE3003800, 0xE3A00005, 0xE3403001, 0xE12FFF33, 0xE2800001,
                        0xE8BD8010};
        const decompile::Function f = function_of(kArm, code, {}, thumb ? kThumbReturn : kArmReturn);
        says(f.c, "=func_0x00010800(5);");
        const decompile::Reference call{Kind::Call, kAt + 16, kOther};
        CHECK(std::ranges::contains(f.references, call));

        // The first look at it shows the call as well, and which instruction set it is to.
        armv7::Program program = program_of(code, thumb ? kThumbReturn : kArmReturn);
        decompile::Decompiler decompiler(program);
        const auto found = decompiler.decompile(kArm, {}, decompile::Decompiler::Extent::Calls).references;
        CHECK(found == std::vector{call});
        CHECK_EQ(program.pointer_to(kOther), thumb ? kOther + 1 : kOther);
    }
    // to where there is no program, it stays a call through a pointer
    const Code outside{0xE92D4010, 0xE3003800, 0xE3A00005, 0xE3403101, 0xE12FFF33, 0xE2800001, 0xE8BD8010};
    const decompile::Function f = function_of(kArm, outside);
    CHECK(std::ranges::none_of(f.references, [](const auto& r) { return r.kind == Kind::Call; }));
}

TEST(a_call_through_a_constant_is_not_given_it) {
    // push {r4, lr}; mov r0, #5; mov r1, #6; mov r2, #7; movw r3, #0x0800 (or 801); movt r3, #1; blx r3; pop {r4, pc}
    for (const uint32_t movw : {0xE3003800u, 0xE3003801u}) {
        const Code code{0xE92D4010, 0xE3A00005, 0xE3A01006, 0xE3A02007, movw, 0xE3403001, 0xE12FFF33, 0xE8BD8010};
        const uint32_t there = movw == 0xE3003800 ? kArmReturn : kThumbReturn;
        says(function_of(kArm, code, {}, there).c, "func_0x00010800(5,6,7);");
        armv7::Program program = program_of(code, there);
        const decompile::Callee called{.address = kOther, .called_from = {kAt + 24}};
        says(decompile::Decompiler(program).decompile(kArm, {called}).c, "func_0x00010800(5,6,7);");
    }
    // One that is said to take it does: void g(int32_t, int32_t, int32_t, void *)
    says(c_of(kArm, {0xE92D4010, 0xE3A00005, 0xE3A01006, 0xE3A02007, 0xE3003800, 0xE3403001, 0xE12FFF33, 0xE8BD8010},
              is("void f(void)", "void g(int32_t a, int32_t b, int32_t c, void *d)")),
         "g(5,6,7,g);");
    // Nor is one that is given it by a call that needs no pointer mistaken: ...; movw r3, #0x0800; movt r3, #1; bl g
    says(c_of(kArm, {0xE92D4010, 0xE3A00005, 0xE3A01006, 0xE3A02007, 0xE3003800, 0xE3403001, 0xEB0001F8, 0xE8BD8010}),
         "func_0x00010800(5,6,7,");
}

TEST(a_call_at_the_end_is_a_jump) {
    // movw r3, #0x0801; movs r0, #5; movt r3, #1; bx r3
    const decompile::Function far = function_of(kThumb, {0x0301F640, 0xF2C02005, 0x47180301}, {}, kThumbReturn);
    says(far.c, "func_0x00010800(5);return;");
    // ldr r3, [r0]; ldr r3, [r3, #8]; bx r3: a method of an object, and no table to look for
    const decompile::Function method = function_of(kArm, {0xE5903000, 0xE5933008, 0xE12FFF13});
    says(method.c, "(**(code**)(*param_1+8))();return;");
    CHECK(method.warnings.empty());
    // add r0, r0, #1; b g
    const auto known = [](decompile::Decompiler& d) {
        d.expect_functions(std::make_shared<std::set<uint32_t>>(std::set{kAt, kOther}));
        is("int32_t f(int32_t a)", "int32_t g(int32_t a)")(d);
    };
    says(c_of(kArm, {0xE2800001, 0xEA0001FD}, known), "=g(a+1);");
    // ldr pc, [pc, #-4]; .word g + 1
    says(function_of(kArm, {0xE51FF004, 0x00010801}, known, kThumbReturn).c, "=g(a);");
    armv7::Program program = program_of({0xE51FF004, 0x00010801});
    program.instruction(program.enter(kArm));
    CHECK_EQ(program.pointer_to(kOther), kOther + 1);
}

TEST(floats_and_doubles) {
    // vcvt.f64.f32 d16, s2; vmul.f64 d16, d0, d16; vmov s0, r0; vcvt.f64.s32 d17, s0; vadd.f64 d0, d16, d17; bx lr
    const Code line{0xEEF70AC1, 0xEE600B20, 0xEE000A10, 0xEEF81BC0, 0xEE300BA1, kArmReturn};
    says(c_of(kArm, line, is("double f(double x, float k, int32_t n)")), "returnx*(double)k+(double)n;");
    // vsqrt.f32 s0, s0; bx lr
    says(c_of(kArm, {0xEEB10AC0, kArmReturn}, is("float f(float a)")), "returnSQRT(a);");
    // vldr d0, [pc]; bx lr; .double 3.14159265358979
    says(c_of(kArm, {0xED9F0B00, kArmReturn, 0x54442D11, 0x400921FB}, is("double f(void)")), "return3.14159265358979;");
}

TEST(comparisons_of_floats) {
    // vmov.f64 d16, #2.5; mov r0, #3; vcmp.f64 d0, d16; vmrs APSR_nzcv, fpscr; vcmp.f64 d0, d1; movwgt r0, #2;
    // vmrs APSR_nzcv, fpscr; movge r0, #1; bx lr
    const Code order{0xEEF00B04, 0xE3A00003, 0xEEB40B60, 0xEEF1FA10, 0xEEB40B41, 0xC3000002, 0xEEF1FA10, 0xA3A00001,
                     kArmReturn};
    says(c_of(kArm, order, is("int32_t f(double a, double b)")),
         "iVar1=3;if(2.5<a){iVar1=2;}if(b<=a){iVar1=1;}returniVar1;");
    // vcmp.f64 d0, d1; mov r0, #0; vmrs APSR_nzcv, fpscr; movwCC r0, #1; bx lr
    for (const auto& [condition, text] : std::to_array<std::pair<uint32_t, std::string>>(
             {{0x4, "a<b"}, {0xB, "a<b"}, {0xA, "b<=a"}, {0xC, "b<a"}, {0x9, "a<=b"}, {0x0, "a==b"}, {0x1, "a!=b"}})) {
        const Code compared{0xEEB40B41, 0xE3A00000, 0xEEF1FA10, condition << 28 | 0x03000001, kArmReturn};
        says(c_of(kArm, compared, is("int32_t f(double a, double b)")), "(" + text + ");");
    }
}

TEST(a_double_kept_over_a_call) {
    // push {r11, lr}; vpush {d8}; vmov.f64 d8, d1; vmov.f32 s2, #1.5; bl g; vadd.f64 d0, d0, d8; vpop {d8}; pop {r11,
    // pc}
    const Code kept{0xE92D4800, 0xED2D8B02, 0xEEB08B41, 0xEEB71A08, 0xEB0001FA, 0xEE300B08, 0xECBD8B02, 0xE8BD8800};
    says(c_of(kArm, kept, is("double f(double a, double b)", "double g(double a, float b)")),
         "dVar1=g(a,1.5);returndVar1+b;");
}

TEST(neon_by_its_names) {
    // vld1.32 {d16, d17}, [r1]; vst1.32 {d16, d17}, [r0]; bx lr
    says(c_of(kArm, {0xF4610A8F, 0xF4400A8F, kArmReturn}), "*param_1=*param_2;");
    // vld1.32 {d16, d17}, [r0]; vld1.32 {d18, d19}, [r1]; vadd.i32 q8, q9, q8; vst1.32 {d16, d17}, [r0]; bx lr
    says(c_of(kArm, {0xF4600A8F, 0xF4612A8F, 0xF26208E0, 0xF4400A8F, kArmReturn}),
         "=vadd(*param_2,*param_1,0x20);*param_1=");
    // vld2.8 {d16, d17}, [r2]; vst1.8 {d16}, [r0]; vst1.8 {d17}, [r1]; bx lr
    const std::string c = c_of(kArm, {0xF462080F, 0xF440070F, 0xF441170F, kArmReturn});
    says(c, "uVar1=deinterleave2(0,8,*param_3);uVar2=deinterleave2(1,8,*param_3);*param_1=uVar1;*param_2=uVar2;");
}

const auto kKnown = [](std::set<uint32_t> functions) -> Declare {
    return [at = std::make_shared<std::set<uint32_t>>(std::move(functions))](decompile::Decompiler& d) {
        d.expect_functions(at);
    };
};

TEST(a_call_that_does_not_return) {
    // push {r4, lr}; cmp r0, #0; popne {r4, pc}; bl g; and another function: mov r0, #7; bx lr
    const Code code{0xE92D4010, 0xE3500000, 0x18BD8010, 0xEB0001FB, 0xE3A00007, kArmReturn};
    constexpr uint32_t kNext = kAt + 16;
    const auto last = [](const decompile::Function& f) { return f.code.back().last; };
    const decompile::Function into = function_of(kArm, code);
    says(into.c, "return7;");
    CHECK_EQ(last(into), kNext + 7);
    CHECK(comes_back(into.flow));

    // It is not this one's code where it is known to be another's.
    const decompile::Function before = function_of(kArm, code, kKnown({kAt, kNext, kOther}));
    does_not_say(before.c, "7");
    CHECK_EQ(last(before), kNext - 1);
    CHECK(before.tails.empty());

    // Unless the one that is called is known to return: then this one goes on in the next.
    armv7::Program both = program_of(code);
    decompile::Decompiler with_next(both);
    kKnown({kAt, kNext, kOther})(with_next);
    const decompile::Function on = with_next.decompile(kArm, {{.address = kOther, .returns = true}});
    CHECK(on.tails == std::vector{kNext} && comes_back(on.flow));
    CHECK_EQ(last(on), kNext - 1);
    CHECK(with_next.decompile(kArm, {{.address = kOther}}).tails.empty());  // and it is forgotten again
    // Likewise through a pointer: push {r4, lr}; movw r3, #0x0800; movt r3, #1; blx r3; and another function: bx lr
    armv7::Program by_pointer = program_of({0xE92D4010, 0xE3003800, 0xE3403001, 0xE12FFF33, kArmReturn});
    decompile::Decompiler through(by_pointer);
    kKnown({kAt, kNext, kOther})(through);
    const decompile::Callee known{.address = kOther, .returns = true, .called_from = {kAt + 12}};
    CHECK(through.decompile(kArm, {known}).tails == std::vector{kNext});
    CHECK(through.decompile(kArm, {{.address = kOther, .called_from = {kAt + 12}}}).tails.empty());

    // Nor where the one that is called is known not to return.
    armv7::Program program = program_of(code);
    decompile::Decompiler decompiler(program);
    const std::string alone = decompiler.decompile(kArm).c;
    const decompile::Function told = decompiler.decompile(kArm, {{.address = kOther, .returns = false}});
    does_not_say(told.c, "7");
    CHECK_EQ(last(told), kNext - 1);
    CHECK(told.warnings.empty() && comes_back(told.flow, {kOther}));  // (the other way through it)
    CHECK_EQ(decompiler.decompile(kArm).c, alone);  // and it is forgotten again

    // One that does nothing but call it, or go on for ever, does not return either.
    armv7::Program stops = program_of({0xE92D4010, 0xEB0001FD, 0xE3A00007});
    const decompile::Flow flow = decompile::Decompiler(stops).decompile(kArm).flow;
    CHECK(!comes_back(flow, {kOther}) && comes_back(flow));
    armv7::Program loops = program_of({0xEAFFFFFE});
    CHECK(!comes_back(decompile::Decompiler(loops).decompile(kArm).flow));
    armv7::Program unknown = program_of({0xE3A00007, 0xFFFFFFFF});  // it may go on behind what is no instruction
    CHECK(comes_back(decompile::Decompiler(unknown).decompile(kArm).flow));
}

TEST(whether_it_comes_back) {
    const auto back = [](const Code& code, const std::set<uint32_t>& never, const Declare& setup = {}) {
        armv7::Program program = program_of(code);
        decompile::Decompiler decompiler(program);
        if (setup) {
            setup(decompiler);
        }
        for (const auto extent : {decompile::Decompiler::Extent::Calls, decompile::Decompiler::Extent::All}) {
            const decompile::Flow flow = decompiler.decompile(kArm, {}, extent).flow;
            CHECK(comes_back(flow));
            CHECK_EQ(comes_back(flow, never), comes_back(decompiler.decompile(kArm).flow, never));
        }
        return comes_back(decompiler.decompile(kArm).flow, never);
    };
    // push {r4, lr}; bl g (or blne g); pop {r4, pc}
    CHECK(!back({0xE92D4010, 0xEB0001FD, 0xE8BD8010}, {kOther}));
    CHECK(back({0xE92D4010, 0xEB0001FD, 0xE8BD8010}, {kOther + 4}));
    CHECK(back({0xE92D4010, 0x1B0001FD, 0xE8BD8010}, {kOther}));
    CHECK(back({0xE92D4010, 0x0B0001FD, 0xE8BD8010}, {kOther}));
    // the same through a pointer: movw r3, #0x0800; movt r3, #1; blx r3
    CHECK(!back({0xE92D4010, 0xE3003800, 0xE3403001, 0xE12FFF33, 0xE8BD8010}, {kOther}));
    // through one that is g or h (cmp r0, #0; movw r3, #0x0800; movweq r3, #0x0804; movt r3, #1): it may be either
    CHECK(back({0xE92D4010, 0xE3500000, 0xE3003800, 0x03003804, 0xE3403001, 0xE12FFF33, 0xE8BD8010}, {kOther}));
    // one of two in a row: cmp r0, #0; beq 1f; bl g; 1: bl h; pop {r4, pc}
    const Code two{0xE92D4010, 0xE3500000, 0x0A000000, 0xEB0001FB, 0xEB0001FB, 0xE8BD8010};
    CHECK(back(two, {kOther}));
    CHECK(!back(two, {kOther + 4}));
    // a call at the end, of another function or into the next: mov r0, #1; b g; and push {r4, lr}; bl g; and another
    CHECK(!back({0xE3A00001, 0xEA0001FD}, {kOther}, kKnown({kAt, kOther})));
    const Declare next = kKnown({kAt, kAt + 8, kOther});
    CHECK(!back({0xE92D4010, 0xEB0001FD, kArmReturn}, {kOther}, next));
    CHECK(!back({0xE92D4010, 0xEB0001FD, kArmReturn}, {kAt + 8}, next));
    CHECK(back({0xE92D4010, 0xEB0001FD, kArmReturn}, {}, next));
    // calls_that_only_a_table_leads_to, both ways of it that have none (3f) gone: b 3f is b itself
    const Code table{0xE92D4010, 0xE3500001, 0x979FF100, 0xEAFFFFFE, 0x00010018, 0x00010020,
                     0xEB0001F8, 0xE8BD8010, 0xE3A00007, 0xEB0001F6, 0xE8BD8010};
    CHECK(!back(table, {kOther, kOther + 4}));
    CHECK(back(table, {kOther}));
    CHECK(back(table, {kOther + 4}));
}

TEST(what_a_compiler_puts_where_nothing_may_come) {
    // cmp r0, #0; ldrne r0, [r0]; bxne lr; udf #0
    const decompile::Function f = function_of(kArm, {0xE3500000, 0x15900000, 0x112FFF1E, 0xE7F000F0});
    says(f.c, "do{trap(0);}while(true);");
    CHECK(f.warnings.empty() && comes_back(f.flow));
    CHECK(!comes_back(function_of(kArm, {0xE7F000F0}).flow));
}

TEST(code_that_runs_into_another_function) {
    // mov r0, #1; and another function: bx lr
    const decompile::Function f = function_of(kArm, {0xE3A00001, kArmReturn}, kKnown({kAt, kAt + 4}));
    says(f.c, "func_0x00010004(1);return;");
    CHECK(f.tails == std::vector{kAt + 4});
    // cmp r0, #0; bxne lr; the same
    says(c_of(kArm, {0xE3500000, 0x112FFF1E, kArmReturn}, kKnown({kAt, kAt + 8})),
         "if(param_1==0){func_0x00010008();return;}return;");
}

// patches/ghidra_short_call_argument.patch: without it this is a null pointer that Ghidra follows. (What is left of the
// function that it was found in; the order in which things become known is what matters.)
TEST(a_narrow_argument_of_a_call_that_is_known_late) {
    // bmi 3f; 1: vcvt.f64.f32 d0, s0; vpop {d8}; pop {r4-r10, pc}; 3: movwne r8, #0x0800; movne r4, #1; movtne r8, #1;
    // beq 5f; 4: uxtb r0, r4; add r4, r4, #1; sxth r4, r4; mov r2, #0; blx r8; cmp r4, r6; ble 4b; 5: b 1b
    armv7::Program program = program_of({0x4A000002, 0xEEB70AC0, 0xECBD8B02, 0xE8BD87F0, 0x13008800, 0x13A04001,
                                         0x13408001, 0x0A000006, 0xE6EF0074, 0xE2844001, 0xE6BF4074, 0xE3A02000,
                                         0xE12FFF38, 0xE1540006, 0xDAFFFFF8, 0xEAFFFFF0});
    decompile::Decompiler decompiler(program);
    const std::vector<std::string> takes{"int32_t", "uint32_t", "undefined1"};
    std::string c = decompiler.decompile(kArm, {{.address = kOther, .parameters = takes}}).c;
    std::erase_if(c, [](char at) { return at == ' ' || at == '\n'; });
    says(c, "func_0x00010800((uint32_t)uVar1,param_3,0);");
}

TEST(two_rules_that_undo_each_other) {
    // push {r4, lr}; sub sp, sp, #80; mov r4, r1; cmp r3, #0; add r12, r4, #1; add r3, sp, #76; add r2, r3, r12; bne 1f
    // ldrh r2, [sp, #12]; cmp r2, #0; mov r2, r12; add r4, r3, r4; mov r3, #0; strb r3, [r4, #-62]
    // 1: bne 2f; add r2, sp, #12; 2: add r1, sp, #12; bl g; add sp, sp, #80; pop {r4, pc}
    armv7::Program program = program_of({0xE92D4010, 0xE24DD050, 0xE1A04001, 0xE3530000, 0xE284C001, 0xE28D304C,
                                         0xE083200C, 0x1A000005, 0xE1DD20BC, 0xE3520000, 0xE1A0200C, 0xE0834004,
                                         0xE3A03000, 0xE544303E, 0x1A000000, 0xE28D200C, 0xE28D100C, 0xEB0001ED,
                                         0xE28DD050, 0xE8BD8010});
    decompile::Decompiler decompiler(program);
    const std::vector<std::string> takes{"uint32_t *", "uint32_t *", "undefined4"};
    // (it ends)
    says(decompiler.decompile(kArm, {{.address = kOther, .parameters = takes}}).c, "func_0x00010800(param_1,");
}

TEST(a_call_through_a_pointer_and_one_of_the_system) {
    // push {r4, lr}; mov r3, r0; mov r0, r1; blx r3; add r0, r0, #1; pop {r4, pc}
    says(c_of(kArm, {0xE92D4010, 0xE1A03000, 0xE1A00001, 0xE12FFF33, 0xE2800001, 0xE8BD8010},
              is("int32_t f(int32_t (*of)(int32_t), int32_t a)")), "=(*of)(a);");
    // push {r7, lr}; movs r7, #4; svc #0; adds r0, #1; pop {r7, pc}
    says(c_of(kThumb, {0x2704B580, 0x3001DF00, 0xBF00BD80}), "system_call(0);");
}

TEST(a_register_of_the_chip) {
    // movw r3, #0x2c; movt r3, #0xe000; 1: ldr r0, [r3]; tst r0, #8; beq 1b; bx lr
    const std::string c = c_of(kArm, {0xE300302C, 0xE34E3000, 0xE5930000, 0xE3100008, 0x0AFFFFFC, 0xE12FFF1E},
                               [](decompile::Decompiler& d) { d.declare_data(0xE000002C, "UART_SR", "uint32_t"); });
    says(c, "=UART_SR;");
    says(c, "while((");  // it is read again and again
}

TEST(which_instruction_set_is_known_for_one_function_at_a_time) {
    // bl g, which does not return; then data: 1: .word 0xFAFFFFFF (as code: blx 1b + 4)
    armv7::Program program = program_of({0xEB0001FE, 0xFAFFFFFF});
    CHECK_EQ(program.enter(kArm), kAt);
    CHECK_EQ(program.instruction(kAt).length, 4u);
    CHECK_EQ(program.pointer_to(kOther), kOther);
    CHECK_EQ(program.instruction(kAt + 4).length, 4u);
    CHECK_EQ(program.pointer_to(kAt + 0x104), kAt + 0x105);  // Thumb from behind it on, says the data
    CHECK_EQ(program.enter(kAt + 0x100), kAt + 0x100);
    CHECK_EQ(program.pointer_to(kAt + 0x104), kAt + 0x104);
    CHECK_EQ(program.pointer_to(kAt), kAt);  // before the function: as it starts
    CHECK_EQ(program.enter(kThumb), kAt);
    CHECK_EQ(program.pointer_to(kAt + 0x200), kAt + 0x201);
    CHECK_EQ(program.pointer_to(kAt - 0x100), kAt - 0xFF);

    // what one learns, its clone does not
    const std::unique_ptr<decompile::Program> other = program.clone();
    program.enter(kArm);
    CHECK_EQ(other->pointer_to(kAt), kThumb);
}

TEST(an_instruction_that_is_not_there) {
    armv7::Program program = program_of({}, 0xF0000000);
    const auto length = [&program](uint32_t pointer) { return program.instruction(program.enter(pointer)).length; };
    CHECK_EQ(length(kAt), 4u);
    CHECK_EQ(length(kOther + 4), 0u);  // beyond the end
    CHECK_EQ(length(kAt - 4), 0u);
    CHECK_EQ(length(kAt + 2), 0u);  // not aligned
    CHECK_EQ(length(kOther + 1), 2u);
    CHECK_EQ(length(kOther + 3), 0u);  // the first half of a 32-bit one, at the very end
    const armv7::Program cut(kLanguage, kAt, {0x2D, 0xE9});
    std::array<uint8_t, 4> b{};
    CHECK(!cut.read(0xFFFFFFFF, b) && !cut.read(kAt, b) && !cut.read(kAt - 1, std::span(b).first(1)));
    CHECK(cut.read(kAt + 1, std::span(b).first(1)) && b[0] == 0xE9);
}

TEST(functions_that_only_pointers_lead_to) {
    Code code(0x80);
    code[0] = 0xE3001200;   // movw r1, #0x0200
    code[1] = 0xE3000219;   // movw r0, #0x0219
    code[2] = 0xE3401001;   // movt r1, #1: ARM code at 10200h
    code[3] = 0xE3400001;   // movt r0, #1: Thumb at 10218h
    code[4] = 0xF240BF00;   // Thumb: nop; movw r3, #0x0204
    code[5] = 0xF2C02304;   // movt r3, #1: ARM code at 10204h
    code[6] = 0x00000301;
    code[8] = kAt + 0x208;  // words: a function that sets something first
    code[9] = kAt + 0x210;  // what is not the start of one,
    code[10] = kAt + 0x21B;
    code[11] = kAt + 0x21C;
    code[12] = kAt + 0x220;
    code[13] = kAt + 0x224;
    code[14] = kAt + 0x22A;  // and what is not aligned
    code[15] = 0x20000000;   // nothing of the program
    code[16] = 0xFFFFFFFF;
    code[17] = kAt + 0x7FC;
    code[20] = 0xE3002230;          // movw r2, #0x0230
    code[20 + 17] = 0xE3402001;     // movt r2, #1: too far from it to be about the same
    code.push_back(0xE92D4010);  // 200: push {r4, lr}
    code.push_back(0xE52DB004);  // 204: str r11, [sp, #-4]!
    code.push_back(0xE3A03000);  // 208: mov r3, #0
    code.push_back(0xE52DE004);  // 20C: str lr, [sp, #-4]!
    code.push_back(0xE0800001);  // 210: add r0, r0, r1
    code.push_back(0xE92D4010);  // 214: push {r4, lr}
    code.push_back(0xB410B510);  // 218: push {r4, lr}; 21A: push {r4}
    code.push_back(0x092D4010);  // 21C: pusheq {r4, lr}
    code.push_back(0xE9AD4010);  // 220: stmib sp!, {r4, lr}
    code.push_back(0xE52DB008);  // 224: str r11, [sp, #-8]!
    code.push_back(0x40100000);  // 228: at 22A it would be push {r4, lr}
    code.push_back(0x0000E92D);
    code.push_back(0xE92D4010);  // 230: push {r4, lr}
    const armv7::Program program = program_of(code);
    const std::vector<uint32_t> found{kAt + 0x200, kAt + 0x204, kAt + 0x208, kAt + 0x219};
    CHECK(function_pointers(program, {kAt, kOther + 3}) == found);
    CHECK(function_pointers(program, {kAt - 0x100, 0xFFFFFFFF}).empty());  // it starts where there is nothing to read
    CHECK(function_pointers(program, {kAt, 0xFFFFFFFF}) == found);         // and ends where there is not
    CHECK(function_pointers(program, {kAt, kAt + 0x1FF}).empty());         // not pointed to from there
}

TEST(what_a_function_depends_on) {
    const auto known = [](decompile::Decompiler& d) {
        d.expect_functions(std::make_shared<std::set<uint32_t>>(std::set{kAt, kOther}));
    };
    const auto writes = [](const decompile::Function& f, uint32_t to) {
        return std::ranges::any_of(f.references, [&](const auto& r) { return r.kind == Kind::Write && r.to == to; });
    };
    // movw r3, #0x2004; movt r3, #1; str r1, [r3]; push {r4, lr}; bl g; pop {r4, pc}: a write that a call follows
    const std::vector<uint32_t> before_a_call{0xE3023004, 0xE3403001, 0xE5831000, 0xE92D4010, 0xEB0001FA, 0xE8BD8010};
    CHECK(writes(function_of(kArm, before_a_call), kAt + 0x2004));

    // movw r1, #0x5678; movt r1, #0x1234; bl g; ...: a number, unless something is declared there
    const Code passes{0xE92D4010, 0xE3051678, 0xE3411234, 0xEB0001FB, 0xE8BD8010};
    CHECK(std::ranges::contains(function_of(kArm, passes).constants, 0x12345678U));

    CHECK(function_of(kArm, {0xEA0001FE}, known).tails == std::vector{kOther});         // b g
    CHECK(function_of(kArm, {0xEA0001FE}).tails.empty());                              // of its own code
    CHECK(function_of(kArm, {0xE92D4010, 0xEB0001FD, 0xE8BD4010, 0xEA0001FB}, known).tails.empty());  // called before
}

TEST(a_jump_that_is_a_call_and_the_return) {
    armv7::Program program = program_of({0xEA0001FE});  // b g
    decompile::Decompiler decompiler(program);
    decompiler.expect_functions(std::make_shared<std::set<uint32_t>>(std::set{kAt, kOther}));
    const decompile::Function f = decompiler.decompile(kArm);
    CHECK_EQ(f.statements.size(), size_t{1});
    std::istringstream lines(f.c);
    std::string line;
    for (uint32_t k = 0; k < f.statements.at(0).line; k++) {
        std::getline(lines, line);
    }
    says(line, "func_0x00010800(");
}

TEST(a_warning_of_what_is_not_there) {
    // movw r3, #0x2000; movt r3, #1; ldr r0, [r3]; mov r0, #0; bx lr: of a word where a byte is, and not used
    const auto byte = [](decompile::Decompiler& d) { d.declare_data(kAt + 0x2000, "b", "uint8_t"); };
    CHECK(function_of(kArm, {0xE3023000, 0xE3403001, 0xE5930000, 0xE3A00000, 0xE12FFF1E}, byte).warnings.empty());
    CHECK_EQ(function_of(kArm, {0xE3023000, 0xE3403001, 0xE5930000, 0xE12FFF1E}, byte).warnings.size(), size_t{1});
    CHECK_EQ(function_of(kArm, {0xE3023000, 0xE3403001, 0xE5830000, 0xE12FFF1E}, byte).warnings.size(), size_t{1});
}
