// The decompiler over the e200's lifter, on functions as compilers write them for the embedded ABI. What is asserted is
// what the C says, not how it is spaced: names of temporaries and types that nothing settles are the decompiler's to
// choose.
#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "e200/language.h"
#include "e200/program.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::e200;

namespace {

constexpr uint32_t kAt = 0x10000;
constexpr uint32_t kTable = 0x10700;
constexpr uint32_t kOther = 0x10800;
constexpr uint32_t kCall = 0x48000001;  // bl kOther (image_of has its distance)
constexpr std::array<decompile::Range, 1> kIo{{{0xFFF00000, 0xFFFFFFFF}}};
constexpr std::array<decompile::ChipRegister, 1> kNamed{{{"SR", 0xFFF48010, 4}}};
constexpr std::array<decompile::RegisterValue, 2> kSmallData{{{"r2", 0x18000}, {"r13", 0x40008000}}};
constexpr decompile::Language kLanguage =
    eabi_language("test", {kIo, kNamed, {0x10000, 0x4FFFFFFF}, kSmallData});

using Code = std::vector<uint32_t>;
using Declare = std::function<void(decompile::Decompiler&)>;

std::vector<uint8_t> image_of(const Code& code, const Code& table) {
    std::vector<uint8_t> image(kOther + 4 - kAt);
    const auto put = [&image](uint32_t at, uint32_t word) {
        for (uint32_t k = 0; k < 4; k++) {
            image.at(at - kAt + k) = uint8_t(word >> (24 - 8 * k));
        }
    };
    uint32_t at = kAt;
    for (const uint32_t word : code) {
        put(at, word == kCall ? word | (kOther - at) : word);
        at += 4;
    }
    at = kTable;
    for (const uint32_t word : table) {
        put(at, word);
        at += 4;
    }
    put(kOther, 0x4E800020);
    return image;
}

// The function at kAt, with what `declare` says first; its C without spaces.
decompile::Function function_of(const Code& code, const Declare& declare = {}, const Code& table = {}) {
    e200::Program program(kLanguage, kAt, image_of(code, table));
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
        0x80810008, 0x80A1000C, 0x7C641A14, 0x7C651850,  // lwz 4,8(1); lwz 5,12(1); add 3,4,3; subf 3,5,3
        0x4E800020,                                      // blr
    }, is("int32_t f(int32_t a, int32_t b, int32_t c, int32_t d, int32_t e, int32_t f, int32_t g, int32_t h, "
          "int32_t i, int32_t j)"));
    says(c, "return(i+a)-j;");
    does_not_say(c, "tack");
}

TEST(arguments_on_the_stack_for_another_function) {
    const std::string c = c_of({
        0x7C0802A6, 0x9421FFE8, 0x9001001C, 0x38000009,  // mflr 0; stwu 1,-24(1); stw 0,28(1); li 0,9
        0x90010008, 0x3800000A, 0x9001000C, 0x38600001,  // stw 0,8(1); li 0,10; stw 0,12(1); li 3,1
        0x38800002, 0x38A00003, 0x38C00004, 0x38E00005,  // li 4,2; li 5,3; li 6,4; li 7,5
        0x39000006, 0x39200007, 0x39400008, kCall,       // li 8,6; li 9,7; li 10,8; bl g
        0x8001001C, 0x38210018, 0x7C0803A6, 0x4E800020,  // lwz 0,28(1); addi 1,1,24; mtlr 0; blr
    }, is("void f(void)", "void g(int32_t a, int32_t b, int32_t c, int32_t d, int32_t e, int32_t f, "
                          "int32_t g, int32_t h, int32_t i, int32_t j)"));
    says(c, "g(1,2,3,4,5,6,7,8,9,10);");
    does_not_say(c, "tack");
}

TEST(a_long_long_in_two_registers) {
    says(c_of({
        0x7C862014, 0x7C651914, 0x4E800020,  // addc 4,6,4; adde 3,5,3; blr
    }, is("int64_t f(int64_t a, int64_t b)")), "returna+b;");
    says(c_of({
        0x7C862010, 0x7C651910, 0x4E800020,  // subfc 4,6,4; subfe 3,5,3; blr
    }, is("int64_t f(int64_t a, int64_t b)")), "returna-b;");
    says(c_of({
        0x7C0802A6, 0x9421FFF0, 0x90010014, 0x38A00003,  // mflr 0; stwu 1,-16(1); stw 0,20(1); li 5,3
        kCall, 0x30840001, 0x7C630194, 0x80010014,       // bl g; addic 4,4,1; addze 3,3; lwz 0,20(1)
        0x38210010, 0x7C0803A6, 0x4E800020,              // addi 1,1,16; mtlr 0; blr
    }, is("int64_t f(int64_t a)", "int64_t g(int64_t a, int32_t b)")), "=g(a,3);");
}

TEST(a_list_of_structs) {
    const std::string c = c_of({
        0x28030000, 0x7C641B78, 0x3860FFFF, 0x4D820020,  // cmplwi 3,0; mr 4,3; li 3,-1; beqlr
        0xA0A40008, 0x88C40006, 0xA0E40004, 0x70C60020,  // lhz 5,8(4); lbz 6,6(4); lhz 7,4(4); andi. 6,6,32
        0x7CA72A14, 0xB0A40004, 0x40820014, 0x8084000C,  // add 5,7,5; sth 5,4(4); bne 2f; lwz 4,12(4)
        0x28040000, 0x4082FFDC, 0x4E800020, 0x80640000,  // cmplwi 4,0; bne 1b; blr; lwz 3,0(4)
        0x4E800020,                                      // blr
    }, [](decompile::Decompiler& d) {
        d.add_types({{"thing_t", "struct thing_t { int32_t a; int16_t b; uint8_t c; int16_t d; thing_t *next; };"}});
        d.declare_function(kAt, "f", "int32_t f(thing_t *t)");
    });
    says(c, "t->b=t->b+t->d;");
    says(c, "(t->c&0x20)!=0");
    says(c, "returnt->a;");
    says(c, "t=t->next;");
    says(c, "return-1;");
}

TEST(types_that_point_to_each_other) {
    const auto with = [](std::vector<std::pair<std::string, std::string>> types, const std::string& f) {
        return c_of({
        0x80630004, 0x80630004, 0x4E800020,  // lwz 3,4(3); lwz 3,4(3); blr
        }, [&](decompile::Decompiler& d) {
            d.add_types(types);
            d.declare_function(kAt, "f", f);
        });
    };
    // in any order, by either way to say it, and one inside another
    using Type = std::pair<std::string, std::string>;
    const Type owner{"owner_t", "struct owner_t { pair_t both; struct item_t *first; };"};
    const Type item{"item_t", "struct item_t { int32_t b; owner_t *owner; item_t *next; };"};
    const Type pair{"pair_t", "union pair_t { int32_t whole; item_t *of; };"};
    for (const auto& order : {std::vector{owner, item, pair}, {pair, item, owner}, {item, owner, pair}}) {
        says(with(order, "item_t *f(item_t *i)"), "returni->owner->first;");
    }
    const auto refused = [&with](const std::vector<std::pair<std::string, std::string>>& types) -> std::string {
        try {
            with(types, "");
        } catch (const std::runtime_error& e) {
            return e.what();
        }
        return "";
    };
    says(refused({{"a_t", "struct a_t { b_t b; };"}, {"b_t", "struct b_t { a_t a; };"}}), "a_t: it is made of itself");
    says(refused({{"a_t", "struct a_t { a_t *next; nothing_t n; };"}}), "type a_t");
    says(refused({{"a_t", "struct a_t { int32_t n; ;"}, {"b_t", "struct b_t { a_t *a; };"}}), "type a_t");
    says(refused({{"a_t", ""}}), "a_t");
    says(refused({{"a_t", "struct b_t { int32_t n; };"}}), "a_t: its definition defines something else");
    // the layout is what it is without the pointer to itself
    e200::Program program(kLanguage, kAt, image_of({}, {}));
    decompile::Decompiler d(program);
    const std::string members = "uint8_t a; int64_t b; uint16_t c : 3; uint16_t d : 13; uint8_t e; uint8_t f : 2; ";
    d.add_types({{"plain_t", "struct plain_t { " + members + "void *next; };"},
                 {"own_t", "struct own_t { " + members + "struct own_t *next; };"}});
    CHECK_EQ(d.describe("own_t").size, 24u);
    CHECK_EQ(d.describe("plain_t").size, 24u);
    for (const char* const type : {"own_t", "plain_t"}) {
        const std::vector<decompile::Type::Member> of = d.describe(type).members;
        CHECK_EQ(of.back().offset, 20u);
        CHECK(std::ranges::any_of(of, [](const auto& m) { return m.name == "e" && m.offset == 18; }));
    }
    CHECK_EQ(d.describe("own_t").members.back().type, "own_t *");
    std::vector<std::string> bits;
    for (const std::string type : {"own_t", "plain_t"}) {
        bits.push_back(c_of({
        0xA0630010, 0x5463077E, 0x4E800020,  // lhz 3,16(3); rlwinm 3,3,0,29,31; blr
        }, [&](decompile::Decompiler& to) {
            const std::string next = type == "own_t" ? "own_t *next" : "void *next";
            to.add_types({{type, "struct " + type + " { " + members + next + "; };"}});
            to.declare_function(kAt, "f", "uint16_t f(" + type + " *p)");
        }));
        std::string& c = bits.back();
        c.erase(c.find(type), type.size());
    }
    says(bits.at(0), "p->c");
    CHECK_EQ(bits.at(0), bits.at(1));
    // a member with a type's name is still a member, when nothing points to that type
    CHECK_EQ(refused({{"b", "struct b { a x; };"}, {"a", "struct a { int32_t b; };"}}), "");
}

TEST(a_float_in_a_general_register) {
    const std::string c = c_of({
        0x3CA04000, 0x80A50100, 0x10032ACC, 0x40810014,  // lis 5,0x4000; lwz 5,0x100(5); efscmpgt 0,3,5; ble 1f
        0x108022D1, 0x10632AC8, 0x106322C0, 0x4E800020,  // efscfsi 4,4; efsmul 3,3,5; efsadd 3,3,4; blr
        0x106302C6, 0x4E800020,                          // efsneg 3,3; blr
    }, [](decompile::Decompiler& d) {
        d.declare_data(0x40000100, "gain", "float");
        d.declare_function(kAt, "f", "float f(float x, int32_t n)");
    });
    says(c, "gain<x");
    says(c, "returnx*gain+(float)n;");
    says(c, "return-x;");
}

TEST(a_division_by_a_shift) {
    says(c_of({
        0x7C631E70, 0x7C630194, 0x4E800020,  // srawi 3,3,3; addze 3,3; blr
    }, is("int32_t f(int32_t a)")), "returna/8;");
    says(c_of({
        0x7C642670, 0x7C840194, 0x54842036, 0x7C641850,  // srawi 4,3,4; addze 4,4; slwi 4,4,4; subf 3,4,3
        0x4E800020,                                      // blr
    }, is("int32_t f(int32_t a)")), "returna%0x10;");
    says(c_of({
        0x7C630E70, 0x7C630194, 0x4E800020,  // srawi 3,3,1; addze 3,3; blr
    }, is("int32_t f(int32_t a)")), "returna/2;");
    // the carry of another number's shift is no part of this one's division
    does_not_say(c_of({
        0x7C651E70, 0x7C841E70, 0x7C650194, 0x4E800020,  // srawi 5,3,3; srawi 4,4,3; addze 3,5; blr
    }, is("int32_t f(int32_t a, int32_t b)")), "/");
}

TEST(a_comparison_by_way_of_the_condition_register) {
    says(c_of({
        0x7C032000, 0x7C600026, 0x54631FFE, 0x4E800020,  // cmpw 3,4; mfcr 3; rlwinm 3,3,3,31,31; blr
    }, is("bool f(int32_t a, int32_t b)")), "returna==b;");
}

TEST(what_is_saved_for_the_caller_is_not_said) {
    const std::string c = c_of({
        0x7C0802A6, 0x9421FFE8, 0x9001001C, 0x7D800026,  // mflr 0; stwu 1,-24(1); stw 0,28(1); mfcr 12
        0x9181000C, 0x93E10014, 0x7C7F1B78, 0x2D040000,  // stw 12,12(1); stw 31,20(1); mr 31,3; cmpwi 2,4,0
        kCall, 0x418A0008, 0x7C63FA14, 0x8001001C,       // bl g; beq 2,1f; add 3,3,31; lwz 0,28(1)
        0x8181000C, 0x7C0803A6, 0x83E10014, 0x7D820120,  // lwz 12,12(1); mtlr 0; lwz 31,20(1); mtcrf 0x20,12
        0x38210018, 0x4E800020,                          // addi 1,1,24; blr
    }, is("int32_t f(int32_t a, int32_t b)", "int32_t g(int32_t a)"));
    says(c, "=g(a);");
    says(c, "b!=0");
    does_not_say(c, "cr");
    does_not_say(c, "tack");
    const std::string many = c_of({
        0x9421FFE0, 0x7C0802A6, 0xBFA10014, 0x90010024,  // stwu 1,-32(1); mflr 0; stmw 29,20(1); stw 0,36(1)
        0x7C7D1B78, 0x7C9E2378, 0x7CBF2B78, kCall,       // mr 29,3; mr 30,4; mr 31,5; bl g
        0x7C63EA14, 0x7C63F214, 0x7C63FA14, 0x80010024,  // add 3,3,29; add 3,3,30; add 3,3,31; lwz 0,36(1)
        0xBBA10014, 0x7C0803A6, 0x38210020, 0x4E800020,  // lmw 29,20(1); mtlr 0; addi 1,1,32; blr
    }, is("int32_t f(int32_t a, int32_t b, int32_t c)", "int32_t g(int32_t a)"));
    says(many, "=g(a);");
    does_not_say(many, "tack");
    does_not_say(many, "unaff");
}

TEST(one_of_two_without_a_jump) {
    const std::string c = c_of({
        0x7C032000, 0x7C63205E, 0x4E800020,  // cmpw 3,4; iselgt 3,3,4; blr
    }, is("int32_t f(int32_t a, int32_t b)"));
    says(c, "if(a<=b){a=b;}returna;");
}

const Code kSwitch{
        0x28030003, 0x4181003C, 0x3CA00001, 0x5463103A,  // cmplwi 3,3; bgt 9f; lis 5,0x1; slwi 3,3,2
        0x38A50700, 0x7C65182E, 0x7C6903A6, 0x4E800420,  // addi 5,5,0x700; lwzx 3,5,3; mtctr 3; bctr
        0x7C832378, 0x4E800020, 0x5483083C, 0x4E800020,  // mr 3,4; blr; slwi 3,4,1; blr
        0x20640064, 0x4E800020, 0x1C640007, 0x4E800020,  // subfic 3,4,100; blr; mulli 3,4,7; blr
        0x3860FFFF, 0x4E800020,                          // li 3,-1; blr
};
const Code kCases{0x10020, 0x10028, 0x10030, 0x10038};

TEST(a_switch_by_a_table) {
    const std::string c = function_of(kSwitch, is("int32_t f(uint32_t which, int32_t v)"), kCases).c;
    says(c, "switch(which)");
    says(c, "case1:returnv<<1;");
    says(c, "case2:return100-v;");
    says(c, "case3:returnv*7;");
    says(c, "return-1;");
}

TEST(a_switch_whose_table_is_not_one) {
    // to where there is no code
    const decompile::Function f = function_of(kSwitch, {}, {0x10021, 0x90000000, 0, 0xFFFFFFFF});
    CHECK(!f.warnings.empty());
}

TEST(the_small_data_areas) {
    const std::string c = c_of({
        0x808D8010, 0x80A20008, 0x7C632214, 0x7C632A14,  // lwz 4,-0x7FF0(13); lwz 5,8(2); add 3,3,4; add 3,3,5
        0x4E800020,                                      // blr
    }, [](decompile::Decompiler& d) {
        d.declare_data(0x40000010, "in_ram", "int32_t");
        d.declare_data(0x18008, "in_flash", "int32_t");
        d.declare_function(kAt, "f", "int32_t f(int32_t a)");
    });
    says(c, "in_ram");
    says(c, "in_flash");
    does_not_say(c, "r13");
    does_not_say(c, "r2");
}

TEST(registers_of_the_chip) {
    const std::string c = c_of({
        0x3D20FFF4, 0x61298000, 0x38000003, 0x90090010,  // lis 9,0xFFF4; ori 9,9,0x8000; li 0,3; stw 0,0x10(9)
        0x80090010, 0x70000080, 0x4182FFF8, 0x4E800020,  // lwz 0,0x10(9); andi. 0,0,0x80; beq 1b; blr
    }, [](decompile::Decompiler& d) {
        for (const decompile::ChipRegister& each : kNamed) {
            d.declare_data(each.address, std::string(each.name), std::string(each.type()));
        }
    });
    says(c, "SR=3;");
    says(c, "=SR;}while(");  // read each time around
}

TEST(calls_through_a_pointer) {
    const std::string c = c_of({
        0x7C0802A6, 0x9421FFF0, 0x90010014, 0x7C6903A6,  // mflr 0; stwu 1,-16(1); stw 0,20(1); mtctr 3
        0x7C832378, 0x4E800421, 0x38630001, 0x80010014,  // mr 3,4; bctrl; addi 3,3,1; lwz 0,20(1)
        0x38210010, 0x7C0803A6, 0x4E800020,              // addi 1,1,16; mtlr 0; blr
    }, is("int32_t f(int32_t (*of)(int32_t), int32_t a)"));
    says(c, "=(*of)(a);");
    says(c, "+1;");
}

TEST(a_jump_to_a_function_is_a_call) {
    const auto with = [](const std::string& f, const std::string& g, std::set<uint32_t> functions) {
        return [=](decompile::Decompiler& d) {
            is(f, g)(d);
            d.expect_functions(std::make_shared<std::set<uint32_t>>(functions));
        };
    };
    const Code jumps{0x38600005, 0x480007FC};  // li 3,5; b g
    const std::string one = "int32_t f(void)";
    const std::string other = "int32_t g(int32_t a)";
    says(c_of(jumps, with(one, other, {kAt, kOther})), "iVar1=g(5);returniVar1;");
    const decompile::Function known = function_of(jumps, with(one, other, {kAt, kOther}));
    CHECK(known.jumps.empty());
    CHECK(std::ranges::any_of(known.references, [](const decompile::Reference& r) {
        return r.kind == decompile::Reference::Kind::Call && r.to == kOther;
    }));
    // until it is known to be one, it is more of the same function, which says where it went
    const decompile::Function unknown = function_of(jumps, with(one, other, {kAt}));
    says(unknown.c, "return5;");
    CHECK(std::ranges::contains(unknown.jumps, kOther));
    // back to the start is a loop
    const std::string c = c_of({
        0x2C030000, 0x41810008, 0x4E800020,  // cmpwi 3,0; bgt 1f; blr
        0x3863FFFF, 0x4BFFFFF0,              // 1: addi 3,3,-1; b f
    }, with("int32_t f(int32_t a)", other, {kAt, kOther}));
    does_not_say(c, "returnf(");
    CHECK(c.contains("for(") || c.contains("while("));
}

TEST(handlers_from_the_vectors_that_a_program_sets) {
    std::vector<uint8_t> image = image_of({
        0x3D200001, 0x61290008, 0x7D3F0BA6,  // lis 9,1; ori 9,9,8; mtspr IVPR,9: its high half
        0x39000620, 0x7D1063A6,              // li 8,620h; mtspr IVOR0,8
        0x3CE00002, 0x60E70640, 0x7CF463A6,  // lis 7,2; ori 7,7,640h; mtspr IVOR4,7: its low half counts
        0x3CE00000, 0x38E70660, 0x7CF283A6,  // lis 7,0; addi 7,7,660h; mtspr IVOR34,7
        0x38E00680, 0x80E30000, 0x7CF163A6,  // li 7,680h; lwz 7,0(3); mtspr IVOR1,7: from memory
        0x38E00680, 0x4E800020, 0x7CF263A6,  // li 7,680h; blr; mtspr IVOR2,7: from who knows where
        0x38E00700, 0x7CFF63A6,              // li 7,700h; mtspr IVOR15,7: no instruction there
    }, {});
    for (const size_t at : {0x620u, 0x640u, 0x660u, 0x680u}) {
        std::ranges::copy(std::array<uint8_t, 4>{0x4E, 0x80, 0x00, 0x20}, image.begin() + ptrdiff_t(at));
    }
    e200::Program program(kLanguage, kAt, image);
    CHECK(interrupt_handlers(program, {kAt, kAt + 0x100}) == std::vector<uint32_t>({0x10620, 0x10640, 0x10660}));
    CHECK(interrupt_handlers(program, {kAt + 12, kAt + 0x100}).empty());  // no IVPR
    CHECK(interrupt_handlers(program, {kAt, 0xFFFFFFFF}).size() == 3);   // more than there is
}

TEST(a_system_call_gives_a_result) {
    const std::string c = c_of({
        0x38000005, 0x44000002, 0x2C030000, 0x4C800020,  // li 0,5; sc; cmpwi 3,0; bgelr
        0x3860FFFF, 0x4E800020,                          // li 3,-1; blr
    });
    says(c, "system_call(5)");
    says(c, "=(*");
    says(c, "<0");
}

TEST(a_loop_that_starts_below_zero) {
    // sthu adds before it stores: the pointer starts at -2, where there is no whole word before the end of memory
    const std::string c = c_of({
        0x80830000, 0x38A0FFFE, 0x38C00010, 0x7CC903A6,  // lwz 4,0(3); li 5,-2; li 6,16; mtctr 6
        0xB4850002, 0x4200FFFC, 0x4E800020,              // sthu 4,2(5); bdnz 1b; blr
    }, is("void f(uint32_t *a)"));
    says(c, "do{");
}

TEST(where_the_debugger_finds_a_variable) {
    const decompile::Function f = function_of({
        0x9421FFE0, 0x7C0802A6, 0x90010024, 0x93E1001C,  // stwu 1,-32(1); mflr 0; stw 0,36(1); stw 31,28(1)
        0x7C7F1B78, 0x38610008, kCall, 0x80610008,       // mr 31,3; addi 3,1,8; bl g; lwz 3,8(1)
        0x7C63FA14, 0x80010024, 0x83E1001C, 0x7C0803A6,  // add 3,3,31; lwz 0,36(1); lwz 31,28(1); mtlr 0
        0x38210020, 0x4E800020,                          // addi 1,1,32; blr
    }, is("int32_t f(int32_t first)", "void g(int32_t *n)"));
    says(f.c, "[0]+first;");
    const auto first = std::ranges::find(f.locals, "first", &decompile::Local::name);
    CHECK(first != f.locals.end() && !first->holders.empty());
    const auto held_in = [&first](const std::string& name) {
        return std::ranges::any_of(first->holders, [&name](const decompile::Holder& h) {
            return h.registers == std::vector<std::string>{name};
        });
    };
    CHECK(held_in("r3") && held_in("r31"));
    // and the one on the stack from r1, when the frame is there
    CHECK(std::ranges::any_of(f.locals, [](const decompile::Local& l) {
        return std::ranges::any_of(l.holders, [](const decompile::Holder& h) {
            return h.stack == "r1" && h.offset == 8;
        });
    }));
}

TEST(code_that_stops_short) {
    // bl, and the image ends in the middle of the next instruction
    e200::Program program(kLanguage, kAt, {0x48, 0, 0, 0x81, 0x38, 0x60});
    decompile::Decompiler decompiler(program);
    CHECK(!decompiler.decompile(kAt).warnings.empty());
    CHECK_EQ(program.instruction(kAt).length, 4u);
    CHECK_EQ(program.instruction(kAt + 4).length, 0u);
    CHECK_EQ(program.instruction(kAt + 2).length, 0u);  // between two
    CHECK_EQ(program.instruction(kAt - 4).length, 0u);
    std::array<uint8_t, 2> two{};
    CHECK(program.read(kAt + 4, two));
    CHECK(!program.read(kAt + 5, two));
    CHECK(!program.read(kAt - 1, two));
    CHECK(!program.read(0xFFFFFFFF, two));
    e200::Program undefined(kLanguage, kAt, {0, 0, 0, 0});
    CHECK_EQ(undefined.instruction(kAt).length, 0u);
}
