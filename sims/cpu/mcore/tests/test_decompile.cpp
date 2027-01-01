// The decompiler over the M·CORE's lifter, on functions as GCC writes them (mcore-elf-gcc -Os -m340 -mdiv, of C written
// for this). What is asserted is what the C says, not how it is spaced: names of temporaries and types that nothing
// settles are the decompiler's to choose.
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "mcore/language.h"
#include "mcore/program.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::mcore;

namespace {

constexpr uint32_t kAt = 0x10000;
constexpr uint32_t kTable = 0x10700;
constexpr uint32_t kOther = 0x10800;
constexpr std::array<decompile::Range, 1> kIo{{{0xFFF00000, 0xFFFFFFFF}}};
constexpr std::array<decompile::ChipRegister, 1> kNamed{{{"SR", 0xFFF48010, 4}}};
constexpr decompile::Language kLanguage = abi_language("test", {kIo, kNamed, {0x10000, 0x4FFFFFFF}});

using Code = std::vector<uint16_t>;
using Declare = std::function<void(decompile::Decompiler&)>;

std::vector<uint8_t> image_of(const Code& code, const std::vector<uint32_t>& table) {
    std::vector<uint8_t> image(kOther + 2 - kAt);
    const auto put = [&image](uint32_t at, uint16_t word) {
        image.at(at - kAt) = uint8_t(word >> 8);
        image.at(at - kAt + 1) = uint8_t(word);
    };
    for (uint32_t at = kAt; const uint16_t word : code) {
        put(at, word);
        at += 2;
    }
    for (uint32_t at = kTable; const uint32_t entry : table) {
        put(at, uint16_t(entry >> 16));
        put(at + 2, uint16_t(entry));
        at += 4;
    }
    put(kOther, 0x00CF);  // jmp r15
    return image;
}

// The function at kAt, with what `declare` says first; its C without spaces.
decompile::Function function_of(const Code& code, const Declare& declare, const std::vector<uint32_t>& table = {}) {
    mcore::Program program(kLanguage, kAt, image_of(code, table));
    decompile::Decompiler decompiler(program);
    declare(decompiler);
    decompile::Function f = decompiler.decompile(kAt);
    CHECK_EQ(decompiler.decompile(kAt).c, f.c);  // it leaves nothing behind
    std::erase_if(f.c, [](char c) { return c == ' ' || c == '\n'; });
    return f;
}
std::string c_of(const Code& code, const Declare& declare) {
    return function_of(code, declare).c;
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

TEST(arguments_in_registers_and_on_the_stack) {
    const std::string c = c_of({
        0x8700, 0x1C72, 0x8710, 0x0572,  // ld r7,(r0,0); addu r2,r7; ld r7,(r0,4); subu r2,r7
        0x00CF,                          // jmp r15
    }, is("int32_t f(int32_t a, int32_t b, int32_t c, int32_t d, int32_t e, int32_t f, int32_t g, int32_t h)"));
    says(c, "return(a+g)-h;");
    does_not_say(c, "tack");
}

// An odd register is left out before a long long: a in r2, b in r4:r5, c in r6:r7.
TEST(a_long_long_in_two_registers) {
    const std::string c = c_of({
        0x0D55, 0x0675, 0x0664, 0x1227,  // cmplt r5,r5; addc r5,r7; addc r4,r6; mov r7,r2
        0x1226, 0x3BF6, 0x1242, 0x1253,  // mov r6,r2; asri r6,31; mov r2,r4; mov r3,r5
        0x0D33, 0x0673, 0x0662, 0x00CF,  // cmplt r3,r3; addc r3,r7; addc r2,r6; jmp r15
    }, is("int64_t f(int32_t a, int64_t b, int64_t c)"));
    says(c, "b+c");  // (that the last sum is one of 64 bits too, it does not see: of a there are only 32)
    does_not_say(c, "tack");
}

TEST(a_call_with_a_long_long) {
    const std::string c = c_of({
        0x24F0, 0x9F00, 0x9D10, 0x9C20,  // subi r0,16; st r15,(r0,0); st r13,(r0,4); st r12,(r0,8)
        0x122C, 0x123D, 0x6034, 0x7F04,  // mov r12,r2; mov r13,r3; movi r4,3; jsri g
        0x0C33, 0x07D3, 0x07C2, 0x8F00,  // cmphs r3,r3; subc r3,r13; subc r2,r12; ld r15,(r0,0)
        0x8D10, 0x8C20, 0x20F0, 0x00CF,  // ld r13,(r0,4); ld r12,(r0,8); addi r0,16; jmp r15
        0x0001, 0x0800,
    }, is("int64_t f(int64_t a)", "int64_t g(int64_t a, int32_t b)"));
    says(c, "=g(a,3);");
    says(c, "-a;");
    does_not_say(c, "tack");
}

TEST(registers_that_a_call_preserves) {
    const std::string c = c_of({
        0x24F0, 0x9F20, 0x9E30, 0x122E,  // subi r0,16; st r15,(r0,8); st r14,(r0,12); mov r14,r2
        0x9300, 0x9410, 0x7F05, 0x1CE2,  // st r3,(r0,0); st r4,(r0,4); jsri g; addu r2,r14
        0x8700, 0x1C72, 0x8710, 0x1C72,  // ld r7,(r0,0); addu r2,r7; ld r7,(r0,4); addu r2,r7
        0x8F20, 0x8E30, 0x20F0, 0x00CF,  // ld r15,(r0,8); ld r14,(r0,12); addi r0,16; jmp r15
        0x0001, 0x0800,
    }, is("int32_t f(int32_t a, int32_t b, int32_t c)", "int32_t g(int32_t a)"));
    says(c, "=g(a);");
    says(c, "+a+b+c;");
}

TEST(a_switch_through_a_table) {
    const decompile::Function f = function_of({
        0x6057, 0x0C27, 0xE80F, 0x3C22,  // movi r7,5; cmphs r7,r2; bf default; lsli r2,2
        0x7708, 0x1C72, 0x8702, 0x00C7,  // lrw r7,table; addu r2,r7; ld r7,(r2,0); jmp r7
        0x1232, 0x00CF,                  // 0: mov r2,r3; jmp r15
        0x3C13, 0xF7FC,                  // 1: lsli r3,1; br 0
        0x6647, 0x1473, 0xF7F9,          // 2: movi r7,100; rsub r3,r7; br 0
        0x6057, 0x1773, 0xF7F6,          // 3: movi r7,5; xor r3,r7; br 0
        0x2C03, 0xF7F4,                  // default: bmaski r3,32; br 0
        0x0001, 0x0700,
    }, is("int32_t f(uint32_t which, int32_t v)"), {0x10010, 0x10014, 0x10018, 0x1001E, 0x10010, 0x10014});
    says(f.c, "switch(which)");
    says(f.c, "case3:");
    says(f.c, "100-v");
    says(f.c, "v^5");
    says(f.c, "default:v=0xffffffff;");
}

TEST(a_list_of_structs) {
    const std::string c = c_of({
        0x2A02, 0xE002, 0x2C02, 0x00CF,  // cmpnei r2,0; bt 1f; bmaski r2,32; jmp r15
        0xC722, 0xC642, 0x1C67, 0xD722,  // 1: ldh r7,(r2,4); ldh r6,(r2,8); addu r7,r6; sth r7,(r2,4)
        0xA762, 0x6206, 0x0E67, 0xE002,  // ldb r7,(r2,6); movi r6,32; tst r7,r6; bt 2f
        0x8202, 0x00CF, 0x8232, 0xF7F0,  // ld r2,(r2,0); jmp r15; 2: ld r2,(r2,12); br 0
    }, [](decompile::Decompiler& d) {
        d.add_types({{"thing_t", "struct thing_t { int32_t a; int16_t b; uint8_t c; int16_t d; thing_t *next; };"}});
        d.declare_function(kAt, "f", "int32_t f(thing_t *t)");
    });
    says(c, "t->b=t->b+t->d;");
    says(c, "(t->c&0x20)");
    says(c, "returnt->a;");
    says(c, "t=t->next");
    says(c, "return-1;");
}

TEST(a_call_through_a_pointer) {
    says(c_of({
        0x2470, 0x9F00, 0x1227, 0x1232,  // subi r0,8; st r15,(r0,0); mov r7,r2; mov r2,r3
        0x00D7, 0x2002, 0x8F00, 0x2070,  // jsr r7; addi r2,1; ld r15,(r0,0); addi r0,8
        0x00CF,                          // jmp r15
    }, is("int32_t f(void *g, int32_t a)")), "(*g)(a)");
}

TEST(what_is_conditional) {
    const std::string smaller = c_of({0x0D23, 0x0232, 0x00CF}, is("int32_t f(int32_t a, int32_t b)"));
    says(smaller, "if(a<=b){b=a;}returnb;");  // cmplt r3,r2; movt r2,r3; jmp r15
    const std::string same = c_of({0x0F32, 0x0032, 0x00CF}, is("bool f(int32_t a, int32_t b)"));
    says(same, "a==b");  // cmpne r2,r3; mvcv r2; jmp r15
}

TEST(a_literal_is_a_number_and_a_division_one) {
    const std::string c = c_of({
        0x7704, 0x0C27, 0xE002, 0x7203,  // lrw r7,0x12345678; cmphs r7,r2; bt 1f; lrw r2,1000000
        0x00CF, 0x6072, 0x00CF, 0x0000,  // jmp r15; 1: movi r2,7; jmp r15
        0x1234, 0x5678, 0x000F, 0x4240,
    }, is("int32_t f(uint32_t a)"));
    says(c, "a<0x12345679");
    says(c, "1000000");
    says(c_of({0x1231, 0x3212, 0x00CF}, is("int32_t f(int32_t a, int32_t b)")), "a/b;");  // mov r1,r3; divs r2,r1
}

TEST(a_register_of_the_chip_by_its_name) {
    says(c_of({
        0x7702, 0x8207, 0x00CF, 0x0000,  // lrw r7,SR; ld r2,(r7,0); jmp r15
        0xFFF4, 0x8010,
    }, [](decompile::Decompiler& d) {
        for (const decompile::ChipRegister& each : kNamed) {
            d.declare_data(each.address, std::string(each.name), std::string(each.type()));
        }
        d.declare_function(kAt, "f", "uint32_t f(void)");
    }), "=SR;");
}

TEST(a_vector_table_names_its_handlers) {
    std::vector<uint32_t> table(64, kOther);
    table[1] = kOther | 1;  // with the other file
    table[2] = 0x200;       // not in the program
    Program program(kLanguage, kAt, image_of({0x00CF}, table));
    CHECK(exception_handlers(program, kTable) == std::vector<uint32_t>{kOther});
}
