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
constexpr decompile::Language kLanguage = c166::keil_language("test", kRegisters);

// The function at kAt, without its white space.
std::string c_of(const std::vector<uint16_t>& words, const std::map<uint32_t, std::string>& names = {}) {
    c166::Program program(kLanguage, {.dpp = {0, 0x304, 3, 3}, .near_page = 3, .ext_value = std::nullopt},
                          [&words](uint32_t address, uint8_t& value) {
                              const uint32_t k = address - kAt;
                              if (address < kAt || k / 2 >= words.size()) {
                                  return false;
                              }
                              value = uint8_t(words[k / 2] >> (8 * (k & 1)));
                              return true;
                          });
    decompile::Decompiler decompiler(program);
    for (const auto& [address, name] : names) {
        decompiler.name_function(address, name);
    }
    std::string text = decompiler.decompile(kAt);
    std::erase_if(text, [](char c) { return c == ' ' || c == '\n'; });
    return text;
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

TEST(no_code_is_an_error_and_not_a_crash) {
    c166::Program program(kLanguage, {}, [](uint32_t, uint8_t&) { return false; });
    decompile::Decompiler decompiler(program);
    std::string c;
    try {
        c = decompiler.decompile(0x1000);
    } catch (const std::runtime_error&) {
        return;
    }
    says(c, "halt_baddata()");
}
