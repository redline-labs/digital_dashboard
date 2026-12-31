// The decompiler over the CPU12's lifter, on functions written here as CodeWarrior's compiler writes them, and on routines
// that do what its library's do, in other code. What is asserted is what the C says, not how it is spaced: names of
// temporaries and types that nothing settles are the decompiler's to choose.
#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "hcs12/language.h"
#include "hcs12/program.h"
#include "hcs12/routines.h"
#include "mctest/test.h"

using namespace sim;
using namespace sim::hcs12;

namespace {

constexpr uint16_t kBase = 0x8000;  // of the image
constexpr uint16_t kAt = 0x8000;
constexpr uint16_t kOther = 0x9000;
constexpr uint16_t kThird = 0xA000;
constexpr std::array<decompile::Range, 1> kIo{{{0x0000, 0x03FF}}};
constexpr std::array<decompile::ChipRegister, 2> kNamed{{{"PORTA", 0x00, 1}, {"TC0", 0x50, 2}}};
constexpr decompile::Language kLanguage = codewarrior_language("test", {kIo, kNamed, {0x0400, 0xFFFF}});

using Code = std::vector<uint8_t>;
using Parts = std::map<uint16_t, Code>;
using Declare = std::function<void(decompile::Decompiler&)>;

constexpr PageWindow kWindow{0x8000, 0xBFFF, 0x0E};

std::vector<uint8_t> image_of(const Parts& parts) {
    std::vector<uint8_t> image;
    for (const auto& [at, bytes] : parts) {
        image.resize(std::max(image.size(), size_t{at} - kBase + bytes.size()), 0x3D);  // RTS
        std::ranges::copy(bytes, image.begin() + (at - kBase));
    }
    return image;
}

// The function at kAt, with what `declare` says first; its C without spaces.
decompile::Function function_of(const Parts& parts, const Declare& declare = {}) {
    hcs12::Program program(kLanguage, kBase, image_of(parts), kWindow);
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
Declare is(const std::string& prototype) {
    return [prototype](decompile::Decompiler& d) { d.declare_function(kAt, "f", prototype); };
}
Declare calls(const std::string& prototype) {
    return [prototype](decompile::Decompiler& d) { d.declare_function(kOther, "g", prototype); };
}
void says(std::string c, const std::string& what) {
    std::erase_if(c, [](char each) { return each == ' ' || each == '\n'; });
    mctest::check(c.contains(what), "\"" + what + "\" in " + c);
}
void does_not_say(const std::string& c, const std::string& what) {
    mctest::check(!c.contains(what), "no \"" + what + "\" in " + c);
}

ReadByte reads(const std::vector<uint8_t>& image) {
    return [&image](uint16_t a) { return a >= kBase && size_t{a} - kBase < image.size() ? image[size_t{a} - kBase] : uint8_t{0}; };
}
std::string name_of(const Code& code) {
    const Routine* const r = routine_at(kBase, reads(code));
    return r == nullptr ? "" : std::string(r->name);
}

// Compares X:D with the long at Y, all flags right.
const Code kCompare{
    0x34, 0x3B,                          // PSHX; PSHD
    0xA3, 0x42, 0xB7, 0xC5,              // SUBD 2,Y; XGDX
    0xE2, 0x41, 0xA2, 0x40,              // SBCB 1,Y; SBCA 0,Y
    0x26, 8,                             // BNE done
    0x04, 0x61, 3, 0x04, 0x45, 2,        // TBNE B,clear; TBEQ X,done
    0x10, 0xFB,                          // clear: ANDCC #$FB
    0x3A, 0x30, 0x3D,                    // done: PULD; PULX; RTS
};
// Shifts X:Y left by B, into X:D.
const Code kShift{
    0x37, 0xB7, 0x64,                    // PSHB; TFR Y,D
    0xE7, 0x80, 0x27, 11,                // again: TST 0,SP; BEQ done
    0x59, 0xB7, 0xC5, 0x55, 0x45,        // ASLD; XGDX; ROLB; ROLA
    0xB7, 0xC5, 0x63, 0x80, 0x20, 0xF1,  // XGDX; DEC 0,SP; BRA again
    0x1B, 0x81, 0x3D,                    // done: LEAS 1,SP; RTS
};
// Goes on by the table behind the call.
const Code kSwitch{
    0x30, 0x97, 0x26, 10,                // PULX; TSTA; BNE default
    0xE1, 0x00, 0x24, 6,                 // CMPB 0,X; BHS default
    0x19, 0xE5, 0xE6, 0x42, 0x20, 2,     // LEAY B,X; LDAB 2,Y; BRA go
    0xE6, 0x01,                          // default: LDAB 1,X
    0x1A, 0xE5, 0x05, 0x02,              // go: LEAX B,X; JMP 2,X
};
Code with(Code code, size_t at, uint8_t v) {
    code.at(at) = v;
    return code;
}

}  // namespace

TEST(the_last_argument_is_in_d_and_the_others_on_the_stack) {
    const Code sub{0xB7, 0xC5, 0xEC, 0x82, 0x34, 0xA3, 0xB1, 0x3D};  // XGDX; LDD 2,SP; PSHX; SUBD 2,SP+; RTS
    says(c_of(sub, is("int16_t f(int16_t a, int16_t b)")), "returna-b;");
}

TEST(each_argument_on_the_stack_is_as_long_as_its_type) {
    // b at 2,SP is one byte, so a is at 3,SP; c is in D
    says(c_of({0xE3, 0x83, 0x6B, 0x82, 0x3D}, is("int16_t f(int16_t a, uint8_t b, int16_t c)")), "returnc+a;");
    // LDAB 2,SP; RTS
    says(c_of({0xE6, 0x82, 0x3D}, is("uint8_t f(int16_t a, uint8_t b, int32_t c)")), "returnb;");
}

TEST(a_long_is_in_x_and_d) {
    // ADDD #5; XGDX; ADCB #0; ADCA #0; XGDX; RTS
    const std::string c = c_of({0xC3, 0, 5, 0xB7, 0xC5, 0xC9, 0, 0x89, 0, 0xB7, 0xC5, 0x3D}, is("int32_t f(int32_t a)"));
    says(c, "returna+5;");
    does_not_say(c, "CARRY");
}

TEST(arguments_for_another_function) {
    const Code code{
        0xCC, 0x12, 0x34, 0x3B,  // LDD #1234; PSHD
        0xC6, 7, 0x37,           // LDAB #7; PSHB
        0xCC, 0x03, 0x02,        // LDD #302
        0x16, 0x90, 0x00,        // JSR 9000
        0x1B, 0x83, 0x3D,        // LEAS 3,SP; RTS
    };
    const decompile::Function f = function_of({{kAt, code}}, calls("void g(uint16_t a, uint8_t b, uint16_t c)"));
    says(f.c, "g(0x1234,7,0x302);");
    CHECK(f.warnings.empty());  // (nothing about a stack pointer that was set)
}

namespace {
// f(): g(0x1234, 0x302), with CALL to `to` in `page`
Code calls_far(uint16_t to, uint8_t page) {
    return {
        0xCC, 0x12, 0x34, 0x3B,                       // LDD #1234; PSHD
        0xCC, 0x03, 0x02,                             // LDD #302
        0x4A, uint8_t(to >> 8), uint8_t(to), page,    // CALL
        0x7C, 0x05, 0x00, 0x1B, 0x82, 0x3D,           // STD 500; LEAS 2,SP; RTS
    };
}
const Code kFarSub{0xB7, 0xC5, 0xEC, 0x83, 0x34, 0xA3, 0xB1, 0x0A};  // XGDX; LDD 3,SP; PSHX; SUBD 2,SP+; RTC
const Code kNearSub{0xB7, 0xC5, 0xEC, 0x82, 0x34, 0xA3, 0xB1, 0x3D};  // the same with 2,SP and RTS
}  // namespace

TEST(a_far_function_has_the_page_below_its_arguments) {
    const std::string c = c_of(kFarSub, is("int16_t f(int16_t a, int16_t b)"));
    says(c, "__farf(");
    says(c, "returna-b;");
    const std::string found = c_of(kFarSub);  // and without a prototype
    says(found, "param_1-param_2;");
    does_not_say(found, "in_stack");
}

TEST(arguments_for_a_far_function) {
    const Parts parts{{kAt, calls_far(kOther, 0x0E)}, {kOther, kFarSub}};
    for (const Declare& declare : {calls("int16_t g(int16_t a, int16_t b)"), Declare{}}) {
        const decompile::Function f = function_of(parts, declare);
        says(f.c, "(0x1234,0x302);");
        CHECK(f.warnings.empty());
        CHECK_EQ(f.references.empty(), false);
    }
}

TEST(what_a_far_function_was_found_to_take) {
    hcs12::Program program(kLanguage, kBase, image_of({{kAt, calls_far(kOther, 0x0E)}, {kOther, kFarSub}}), kWindow);
    decompile::Decompiler decompiler(program);
    decompiler.declare_function(kOther, "g");
    const std::string alone = decompiler.decompile(kAt).c;
    says(alone, "g(0x1234,0x302)");
    says(decompiler.decompile(kAt, {{.address = kOther, .parameters = {{"int16_t", "int16_t"}}}}).c, "g(0x1234,0x302)");
    CHECK(decompiler.decompile(kAt, {{.address = kOther, .parameters = {{"int16_t"}}}}).c != alone);
    CHECK_EQ(decompiler.decompile(kAt).c, alone);
    const auto g = decompiler.decompile(kOther);
    CHECK_EQ(g.parameters.size(), 2u);
    CHECK_EQ(decompiler.decompile(kAt, {{.address = kOther, .parameters = g.parameters}}).warnings.size(), 0u);
}

TEST(a_far_function_that_does_not_come_back) {
    // g(a, b): for (;;) word at 500 = a;  only the CALL says that a is at 3,SP
    const Code forever{0xEC, 0x83, 0x7C, 0x05, 0x00, 0x20, 0xF9};
    hcs12::Program program(kLanguage, kBase, image_of({{kAt, calls_far(kOther, 0x0E)}, {kOther, forever}}), kWindow);
    CHECK_EQ(program.convention_of(kOther), language::kFar);
    CHECK_EQ(program.convention_of(kAt), language::kNear);
    CHECK(program.instruction(kAt + 7).meaning.has_value());
    hcs12::Program nobody(kLanguage, kBase, image_of({{kOther, forever}}), kWindow);
    CHECK_EQ(nobody.convention_of(kOther), language::kNear);
}

TEST(a_far_function_that_comes_back_only_by_a_branch) {
    hcs12::Program program(kLanguage, kBase, image_of({{kOther, {0x27, 2, 0x20, 0xFE, 0x0A}}}), kWindow);  // BEQ over; BRA *; RTC
    CHECK_EQ(program.convention_of(kOther), language::kFar);
}

TEST(a_far_call_through_a_jump) {
    // A000: JMP 9000, which ends in RTC
    const Parts parts{{kAt, calls_far(0xA000, 0x0E)}, {kOther, kFarSub}, {0xA000, {0x06, 0x90, 0x00}}};
    const decompile::Function f = function_of(parts);
    says(f.c, "(0x1234,0x302);");
    CHECK(f.warnings.empty());
}

TEST(a_call_to_what_the_image_does_not_show) {
    const auto is_described = [](const Code& call, const Parts& others, std::optional<PageWindow> window = kWindow) {
        Parts parts = others;
        parts[kAt] = call;
        hcs12::Program program(kLanguage, kBase, image_of(parts), window);
        const auto in = program.instruction(kAt);
        CHECK_EQ(size_t{in.length}, call.size());
        return in.meaning.has_value();
    };
    const Parts far{{kOther, kFarSub}, {0xC000, kFarSub}};
    CHECK(is_described({0x4A, 0x90, 0x00, 0x0E}, far));
    CHECK(!is_described({0x4A, 0x90, 0x00, 0x0D}, far));  // another page
    CHECK(is_described({0x4A, 0xC0, 0x00, 0x0D}, far));   // always there, whatever the page
    CHECK(!is_described({0x4A, 0x90, 0x00, 0x0E}, far, std::nullopt));
    CHECK(!is_described({0x4B, 0xE3, 0x05, 0x00}, far));  // CALL [500,X]
    CHECK(!is_described({0x4B, 0x00, 0x0E}, far));        // CALL 0,X,E
    // the page would stay on the stack, or something else be taken for it
    CHECK(!is_described({0x4A, 0x90, 0x00, 0x0E}, {{kOther, kNearSub}}));
    CHECK(!is_described({0x16, 0x90, 0x00}, far));
    CHECK(is_described({0x16, 0x90, 0x00}, {{kOther, kNearSub}}));

    const decompile::Function f = function_of({{kAt, calls_far(kOther, 0x0D)}, {kOther, kFarSub}});
    CHECK(!f.warnings.empty());
    does_not_say(f.c, "0x302)");
}

TEST(a_function_without_a_prototype_has_its_arguments_in_the_same_order) {
    // the byte at 2,SP goes to 500 and D to 502
    const std::string c = c_of({0x7C, 0x05, 0x02, 0xA6, 0x82, 0x7A, 0x05, 0x00, 0x3D});
    const size_t byte = c.find("param_1");
    const size_t word = c.find("param_2");
    CHECK(byte != std::string::npos && word != std::string::npos && byte < word);
    says(c, "Ram0502=param_2;");
    says(c, "Ram0500=param_1;");
}

TEST(an_argument_of_three_bytes) {
    // LDD 2,SP; STD 500; STY 3,SP; LDD 2,SP; ...: words that share the byte at 3,SP. Whoever calls this is given the type
    // to expect, so it has to be one.
    const Parts parts{{kAt, {0xEC, 0x82, 0x7C, 0x05, 0x00, 0x6D, 0x83, 0xEC, 0x82, 0x7C, 0x05, 0x02, 0xEC, 0x83, 0x7C, 0x05, 0x04, 0x3D}}};
    hcs12::Program program(kLanguage, kBase, image_of(parts));
    decompile::Decompiler decompiler(program);
    const decompile::Function f = decompiler.decompile(kAt);
    CHECK_EQ(f.parameters.size(), 2u);  // (and D, which nothing sets)
    CHECK_EQ(decompiler.size_of(f.parameters.at(0)), 3u);
}

TEST(a_structure_through_a_pointer) {
    const std::string c = c_of({0xB7, 0x45, 0xE6, 0x02, 0x3D}, [](decompile::Decompiler& d) {  // TFR D,X; LDAB 2,X; RTS
        d.add_types({{"thing_t", "struct thing_t { uint16_t a; uint8_t b; };"}});
        d.declare_function(kAt, "f", "uint8_t f(thing_t *p)");
    });
    says(c, "returnp->b;");
}

// The code has an array a byte at a time: no value is as long as all of it.
TEST(an_array_on_the_stack_by_its_place) {
    const Code code{
        0x1B, 0x9C,        // LEAS -4,SP
        0x6B, 0x80,        // STAB 0,SP
        0x6B, 0x83,        // STAB 3,SP
        0xB7, 0x74,        // TFR SP,D
        0x16, 0x90, 0x00,  // JSR kOther
        0x1B, 0x84, 0x3D,  // LEAS 4,SP; RTS
    };
    const auto with_local = [&code](const std::string& place, const std::string& name, const std::string& type) {
        return function_of({{kAt, code}}, [&](decompile::Decompiler& d) {
            d.declare_function(kAt, "f", "void f(uint8_t a)");
            d.declare_function(kOther, "g", "void g(uint8_t *p)");
            d.name_local(kAt, place, name, type);
        });
    };
    const decompile::Function typed = with_local("stack:FFFC:4", "frame", "uint8_t[4]");
    CHECK(typed.not_found.empty());
    says(typed.c, "uint8_tframe[4];");
    says(typed.c, "frame[3]=a;");
    says(typed.c, "g(frame);");

    const decompile::Function shown = with_local("stack:FFFE:1", "nobody", "");
    CHECK_EQ(shown.not_found.size(), 1U);
    const auto local = std::ranges::find_if(shown.locals, [](const auto& l) { return l.place.starts_with("stack:FFFC:"); });
    CHECK(local != shown.locals.end());
    const decompile::Function named = with_local(local->place, "frame", "");
    CHECK(named.not_found.empty());
    says(named.c, "g(frame);");
}

// What a linker takes out of functions to have it once works on the frame of whichever calls it.
const Code kNextOfTheCallers{0xEE, 0x82, 0x08, 0x6E, 0x82, 0x3D};  // LDX 2,SP; INX; STX 2,SP; RTS
Declare in_place(const std::string& prototype) {
    return [prototype](decompile::Decompiler& d) {
        d.declare_function(kAt, "f", "int16_t f(int16_t a)");
        d.declare_function(kOther, "part", prototype);
        d.declare_function(kThird, "g", "void g(void)");
    };
}
const Code kCallsTwice{
    0x3B,                                // PSHD
    0x16, 0x90, 0x00, 0x16, 0x90, 0x00,  // JSR kOther; JSR kOther
    0x3A, 0x3D,                          // PULD; RTS
};

TEST(a_function_that_is_inline) {
    const Parts parts{{kAt, kCallsTwice}, {kOther, kNextOfTheCallers}};
    const decompile::Function f = function_of(parts, in_place("inline void part(void)"));
    says(f.c, "returna+2;");
    does_not_say(f.c, "part");
    // it is still a call, to whoever asks what calls what, and its code is its own
    CHECK(std::ranges::contains(f.references, decompile::Reference{decompile::Reference::Kind::Call, kAt + 1, kOther}));
    CHECK(std::ranges::contains(f.references, decompile::Reference{decompile::Reference::Kind::Call, kAt + 4, kOther}));
    CHECK_EQ(f.code.size(), 1U);
    CHECK_EQ(f.code.front().last, uint32_t(kAt + kCallsTwice.size() - 1));
    // not said to be, it is a call
    says(function_of(parts, in_place("void part(void)")).c, "part();part();");
}

TEST(an_inline_function_that_calls) {
    // JSR kThird before, or JMP kThird instead of its RTS; a caller that ends with JMP kOther
    const Code calls{0x16, 0xA0, 0x00, 0xEE, 0x82, 0x08, 0x6E, 0x82, 0x3D};
    const Code goes_on{0xEE, 0x82, 0x08, 0x6E, 0x82, 0x06, 0xA0, 0x00};
    for (const Code& part : {calls, goes_on}) {
        const std::string c = function_of({{kAt, kCallsTwice}, {kOther, part}, {kThird, {0x3D}}}, [](decompile::Decompiler& d) {
            in_place("inline void part(void)")(d);
            d.expect_functions(std::make_shared<std::set<uint32_t>>(std::set<uint32_t>{kAt, kOther, kThird}));
        }).c;
        says(c, "g();g();");
        says(c, "returna+2;");
    }
    const std::string c = function_of({{kAt, {0x06, 0x90, 0x00}}, {kOther, {0x7B, 0x04, 0x00, 0x3D}}}, [](decompile::Decompiler& d) {
        d.declare_function(kAt, "f", "void f(uint8_t a)");
        d.declare_function(kOther, "part", "inline void part(void)");
        d.expect_functions(std::make_shared<std::set<uint32_t>>(std::set<uint32_t>{kAt, kOther}));
    }).c;
    says(c, "=a;return;");
    does_not_say(c, "part");
}

TEST(what_cannot_be_inline) {
    const auto refused = [](const Code& part) -> std::string {
        try {
            function_of({{kAt, kCallsTwice}, {kOther, part}}, in_place("inline void part(void)"));
        } catch (const std::runtime_error& e) {
            return e.what();
        }
        return "";
    };
    says(refused({0x27, 0x01, 0x08, 0x3D}), "9000cannotbeinline:at9000itbranches");  // BEQ past an INX
    says(refused({0x20, 0xFE}), "goesround");                                        // BRA itself
    says(refused({0x16, 0x90, 0x00, 0x3D}), "callsitself");                          // JSR kOther
}

TEST(registers_of_the_chip) {
    const std::string c = c_of({0xCC, 0x1F, 0x40, 0x5C, 0x50, 0x4C, 0x00, 0x01, 0x3D},  // LDD #8000; STD 50; BSET 0,#1
                               [](decompile::Decompiler& d) {
                                   for (const decompile::ChipRegister& each : kNamed) {
                                       d.declare_data(each.address, std::string(each.name), std::string(each.type()));
                                   }
                               });
    says(c, "TC0=8000;");
    says(c, "PORTA=uVar1|1;");
}

TEST(bits_that_are_tested) {
    // BRSET 500,#4,over; INC 501; over: BRSET 500,#C,over; INC 502; over: RTS
    const std::string c = c_of({0x1E, 0x05, 0x00, 0x04, 3, 0x72, 0x05, 0x01, 0x1E, 0x05, 0x00, 0x0C, 3, 0x72, 0x05, 0x02, 0x3D});
    says(c, "if((uRam0500&4)==0)");
    says(c, "(~uRam0500&0xc)!=0");
}

TEST(a_critical_section) {
    // TFR CCR,A; SEI; INC 500; TFR A,CCR; RTS
    const std::string c = c_of({0xB7, 0x20, 0x14, 0x10, 0x72, 0x05, 0x00, 0xB7, 0x02, 0x3D});
    says(c, "=read_status();disable_interrupts();");
    says(c, "write_status(");
    says(c_of({0x10, 0xEF, 0x3E, 0x3D}), "enable_interrupts();wait();return;");
}

TEST(an_interrupt) {
    const std::string c = c_of({0x72, 0x05, 0x00, 0x0B});  // INC 500; RTI
    says(c, "voidfunc_0x8000(void)");
    says(c, "Ram0500=cRam0500+");
}

TEST(a_routine_is_known_by_what_it_does) {
    CHECK_EQ(name_of(kCompare), "compare X:D with the long at Y");
    CHECK_EQ(name_of(kShift), "shift the long X:Y left by B");
    CHECK_EQ(name_of({0x04, 0xA4, 1, 0x08, 0x3D}), "add one to X:D");            // IBNE D,over; INX; RTS
    CHECK_EQ(name_of({0x3B, 0xB7, 0x04, 0xB7, 0x05, 0x3A, 0x3D}), "extend D to X:D with its sign");
}

TEST(a_routine_that_is_not_quite_it_is_not_known) {
    CHECK_EQ(name_of(with(kCompare, 19, 0xFF)), "");             // Z when only the high word is the same
    CHECK_EQ(name_of({0xAE, 0x40, 0x26, 2, 0xAC, 0x42, 0x3D}), "");  // CPX 0,Y; BNE; CPD 2,Y: N and V of the low word
    CHECK_EQ(name_of(with(kShift, 10, 0x58)), "");               // ASLB for ROLB: right while no bit goes over
    CHECK_EQ(name_of({0x04, 0xA4, 1, 0x08, 0x36, 0x32, 0x72, 0x05, 0, 0x3D}), "");  // and counts at 500
    CHECK_EQ(name_of({0x20, 0xFE}), "");                         // BRA *
    CHECK_EQ(name_of({0x3D}), "");
    CHECK_EQ(name_of({0x3F}), "");
    CHECK_EQ(name_of({}), "");  // (BGND)
}

TEST(longs_compared_by_the_library) {
    // if (total < n) g(1);  with n in X:D
    const Parts parts{{kAt, {
                           0xCD, 0x05, 0x00,        // LDY #500
                           0x16, 0xA0, 0x00,        // JSR A000
                           0x2F, 5,                 // BLE over
                           0xC6, 1, 0x16, 0x90, 0,  // LDAB #1; JSR 9000
                           0x3D,
                       }},
                      {0xA000, kCompare}};
    const std::string c = function_of(parts, [](decompile::Decompiler& d) {
        d.declare_function(kAt, "f", "void f(int32_t n)");
        d.declare_function(kOther, "g", "void g(uint8_t n)");
        d.declare_data(0x500, "total", "int32_t");
    }).c;
    says(c, "if(total<n){g(1);}");
}

TEST(a_long_shifted_by_the_library) {
    // return n << 3;
    const Parts parts{{kAt, {0xB7, 0x46, 0xC6, 3, 0x16, 0xA0, 0x00, 0x3D}}, {0xA000, kShift}};  // TFR D,Y; LDAB #3; JSR
    says(function_of(parts, is("uint32_t f(uint32_t n)")).c, "returnn<<3;");
}

namespace {
// switch (a) with four cases, the last two the same, and a default. The table is as long as `cases` says.
Parts switching(const Code& routine, uint8_t cases = 4) {
    return {{kAt, {
                 0x87, 0x16, 0xA0, 0x00,          // 0  CLRA; JSR A000
                 cases, 22, 4, 10, 16, 16,        // 4  the table; the ways are from 6
                 0xC6, 0x11, 0x7B, 0x05, 0, 0x3D,  // 10 LDAB #11; STAB 500; RTS
                 0xC6, 0x22, 0x7B, 0x05, 0, 0x3D,  // 16
                 0xC6, 0x33, 0x7B, 0x05, 0, 0x3D,  // 22
                 0xC6, 0x44, 0x7B, 0x05, 0, 0x3D,  // 28
             }},
            {0xA000, routine}};
}
}  // namespace

TEST(a_switch_by_a_table_behind_the_call) {
    const std::string c = function_of(switching(kSwitch), is("void f(uint8_t a)")).c;
    says(c, "switch(a)");
    says(c, "case0:");
    says(c, "case2:case3:");
    says(c, "=0x22;");
    says(c, "default:");
    says(c, "=0x44;");
}

TEST(a_call_that_only_looks_like_a_switch) {
    const auto has_none = [](const Parts& parts) { does_not_say(function_of(parts).c, "switch("); };
    has_none(switching({0x3D}));
    has_none(switching(with(kSwitch, 2, 0x20)));    // BRA: always the default
    has_none(switching(with(kSwitch, 11, 0x41)));   // LDAB 1,Y: one case too early
    has_none(switching(with(kSwitch, 6, 0x22)));    // BHI: the count is a case too
}

TEST(a_table_that_the_image_has_not_all_of) {
    Parts parts{{kOther, kSwitch}, {0xFFF8, {0x87, 0x16, 0x90, 0x00, 200, 1, 1, 1}}};
    hcs12::Program program(kLanguage, kBase, image_of(parts));
    const auto call = program.instruction(0xFFF9);
    CHECK_EQ(call.length, 3u);
    CHECK(call.meaning && call.meaning->ops().back().code == pcode::OpCode::Call);
}

TEST(where_the_debugger_finds_an_argument) {
    const decompile::Function f = function_of({{kAt, {
        0x34,                    // 0  PSHX
        0xE3, 0x84,              // 1  ADDD 4,SP
        0x7C, 0x05, 0x00,        // 3  STD 500
        0x30,                    // 6  PULX
        0xE3, 0x82,              // 7  ADDD 2,SP
        0x3D,
    }}}, is("int16_t f(int16_t first, int16_t last)"));
    const auto holder_at = [&f](const std::string& name, uint16_t at) -> decompile::Holder {
        const auto local = std::ranges::find(f.locals, name, &decompile::Local::name);
        CHECK(local != f.locals.end());
        for (const decompile::Holder& h : local->holders) {
            if (std::ranges::any_of(h.code, [at](const decompile::Range& r) {
                    return r.first <= uint32_t{kAt} + at && uint32_t{kAt} + at <= r.last;
                })) {
                return h;
            }
        }
        return {};
    };
    CHECK(holder_at("last", 0).registers == (std::vector<std::string>{"D"}));
    CHECK(holder_at("last", 3).registers.empty());  // the sum is there now
    CHECK_EQ(holder_at("first", 0).stack, "SP");
    CHECK_EQ(holder_at("first", 0).offset, 2);
    CHECK_EQ(holder_at("first", 1).offset, 4);  // X was pushed
    CHECK_EQ(holder_at("first", 7).offset, 2);
}

TEST(where_the_debugger_finds_an_argument_after_a_far_call) {
    const Code code{0x4A, 0x90, 0x00, 0x0E, 0xEC, 0x82, 0x7C, 0x05, 0x00, 0x3D};  // CALL 9000,E; LDD 2,SP; STD 500; RTS
    const decompile::Function f = function_of({{kAt, code}, {kOther, {0x0A}}}, is("void f(int16_t first, int16_t last)"));
    const auto first = std::ranges::find(f.locals, "first", &decompile::Local::name);
    CHECK(first != f.locals.end());
    CHECK(std::ranges::any_of(first->holders, [](const decompile::Holder& h) {
        return h.stack == "SP" && h.offset == 2 &&
               std::ranges::any_of(h.code, [](const decompile::Range& r) { return r.first <= kAt + 4u && kAt + 4u <= r.last; });
    }));
}

TEST(code_that_stops_short) {
    // JSR 9000, and the image ends in the middle of the next instruction
    const decompile::Function f = function_of({{kAt, {0x16, 0x90, 0x00, 0xFC, 0x05}}});
    CHECK(!f.warnings.empty());
    hcs12::Program nothing(kLanguage, kBase, {});
    CHECK_EQ(nothing.instruction(kAt).length, 0u);
    CHECK_EQ(nothing.instruction(0x12345).length, 0u);
    std::array<uint8_t, 2> two{};
    CHECK(!nothing.read(0xFFFF, two));
    const std::array<uint8_t, 2> last{0xA7, 0xFC};  // NOP; and an LDD that would go on at 0
    hcs12::Program end(kLanguage, 0xFFFE, last);
    CHECK_EQ(end.instruction(0xFFFE).length, 1u);
    CHECK_EQ(end.instruction(0xFFFF).length, 0u);
    CHECK(end.read(0xFFFE, two));
    CHECK(!end.read(0xFFFF, two));
    bool threw = false;
    try {
        const std::array<uint8_t, 3> three{};
        const hcs12::Program past(kLanguage, 0xFFFE, three);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

TEST(an_instruction_without_pcode) {
    hcs12::Program program(kLanguage, kBase, std::array<uint8_t, 2>{0x18, 0x3A});  // REV
    CHECK_EQ(program.instruction(kAt).length, 2u);
    CHECK(!program.instruction(kAt).meaning);
    CHECK(!function_of({{kAt, {0x18, 0x3A, 0x3D}}}).warnings.empty());
}

TEST(what_the_hardware_calls) {
    std::vector<uint8_t> image(0x8000, 0xFF);
    const auto vector = [&](uint16_t at, uint16_t to) {
        image.at(at - 0x8000u) = uint8_t(to >> 8);
        image.at(at - 0x7FFFu) = uint8_t(to);
    };
    for (uint16_t at = 0xFF80; at != 0; at = uint16_t(at + 2)) {
        vector(at, 0xC000);
    }
    vector(0xFFFE, 0xC002);
    vector(0xFFF0, 0x0400);  // in RAM: nothing to show
    const hcs12::Program program(kLanguage, kBase, image);
    CHECK(vector_targets(program, 0xFF80) == (std::vector<uint32_t>{0xC000, 0xC002}));
}
