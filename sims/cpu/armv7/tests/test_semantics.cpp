// What the integer instructions do (semantics.h): the interpreter's numbers against the definitions in the ARMv7-A
// manual, and the P-code of every operation against the interpreter. The engines but the JIT share the semantics, so
// that they agree says nothing about them.
#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "armv7/interp.h"
#include "armv7/isa.h"
#include "armv7/lift.h"
#include "lifted.h"
#include "mctest/test.h"

using namespace sim::armv7;

namespace {

constexpr uint32_t kOnes = ~0u, kMin = 0x80000000, kMax = 0x7FFFFFFF;
constexpr uint32_t kN = kCpsrN, kZ = kCpsrZ, kC = kCpsrC, kV = kCpsrV, kQ = kCpsrQ;
constexpr uint32_t kGe0 = 1u << 16, kGe1 = 1u << 17, kGe2 = 1u << 18, kGe3 = 1u << 19;
constexpr uint32_t kFlags = kN | kZ | kC | kV | kQ | kCpsrGe;
constexpr uint32_t kAsItWas = 0x5A5A5A5A;

// Under which of the sixteen values of NZCV each condition holds, a bit each
constexpr auto kConditions = std::to_array<uint32_t>({0xF0F0, 0x0F0F, 0xCCCC, 0x3333, 0xFF00, 0x00FF, 0xAAAA, 0x5555,
                                                      0x0C0C, 0xF3F3, 0xAA55, 0x55AA, 0x0A05, 0xF5FA, 0xFFFF, 0xFFFF});
static_assert([] {
    for (uint32_t cond = 0; cond < 16; ++cond) {
        for (uint32_t nzcv = 0; nzcv < 16; ++nzcv) {
            if (condition_passed(nzcv << 28, cond) != ((kConditions[cond] >> nzcv & 1) != 0)) {
                return false;
            }
        }
    }
    return true;
}());

struct In {
    uint32_t r1 = 0, r2 = 0, r3 = 0;
    uint32_t flags = 0;
    uint32_t r0 = 0;
};
struct Out {
    uint32_t r0 = 0;
    uint32_t flags = 0;
    uint32_t r3 = kAsItWas;
};
struct OnRegisters {
    uint32_t word;  // as clang's assembler has it, not ours
    const char* text;
    In in;
    Out out;
};
struct Loaded {
    uint32_t r0 = 0;
    uint32_t r1 = 0;
    uint32_t r2 = kAsItWas, r3 = kAsItWas;
};
struct LoadVector {
    uint32_t word;
    const char* text;
    In in;
    Loaded out;
};
struct Stored {
    uint32_t at_8 = 0;
    uint32_t r1 = 0;
};
struct StoreVector {
    uint32_t word;
    const char* text;
    In in;
    Stored out;
};
struct Gone {
    uint32_t to = 0;  // bit 0: in Thumb
    uint32_t lr = 0x3000;
};
struct BranchVector {
    uint32_t word;
    const char* text;
    In in;
    Gone out;
};

constexpr auto kArm = std::to_array<OnRegisters>({
    // logical: N and Z of the result, C from the shifter, V as it was
    {0xE0010002, "and r0, r1, r2", {0xFFFF0000, 0xFF00FF00}, {0xFF000000}},
    {0xE0110002, "ands r0, r1, r2", {0xFFFF0000, 0xFF00FF00, 0, kV}, {0xFF000000, kN + kV}},
    {0xE0110002, "ands r0, r1, r2", {1, 2, 0, kC + kN}, {0, kZ + kC}},
    {0xE0210002, "eor r0, r1, r2", {0xFFFF0000, 0xFF00FF00}, {0x00FFFF00}},
    {0xE1810002, "orr r0, r1, r2", {0xFFFF0000, 0xFF00FF00}, {0xFFFFFF00}},
    {0xE1C10002, "bic r0, r1, r2", {0xFFFF0000, 0xFF00FF00}, {0x00FF0000}},
    {0xE1E00002, "mvn r0, r2", {0, 0x0F0F0F0F}, {0xF0F0F0F0}},
    {0xE3B00000, "movs r0, #0", {0, 0, 0, kC + kN}, {0, kZ + kC}},
    {0xE3B0020F, "movs r0, #0xF0000000", {0}, {0xF0000000, kN + kC}},
    {0xE3B00E3F, "movs r0, #0x3F0", {0, 0, 0, kC}, {0x3F0, 0}},
    {0xE3B000F0, "movs r0, #0xF0", {0, 0, 0, kC}, {0xF0, kC}},
    {0xE1110002, "tst r1, r2", {kMin, 0xC0000000, 0, kV}, {0, kN + kV}},
    {0xE1310002, "teq r1, r2", {5, 5, 0, kC}, {0, kZ + kC}},
    // the shifter's carry: the last bit out; by a register, any amount below 256
    {0xE1B00082, "movs r0, r2, lsl #1", {0, 0x80000001}, {2, kC}},
    {0xE1B00F82, "movs r0, r2, lsl #31", {0, 3}, {kMin, kN + kC}},
    {0xE1B000A2, "movs r0, r2, lsr #1", {0, 0x80000001}, {0x40000000, kC}},
    {0xE1B00022, "movs r0, r2, lsr #32", {0, 0x80000001}, {0, kZ + kC}},
    {0xE1B000C2, "movs r0, r2, asr #1", {0, 0x80000002, 0, kC}, {0xC0000001, kN}},
    {0xE1B00042, "movs r0, r2, asr #32", {0, kMin}, {kOnes, kN + kC}},
    {0xE1B00262, "movs r0, r2, ror #4", {0, 0x00000018}, {0x80000001, kN + kC}},
    {0xE1B00062, "movs r0, r2, rrx", {0, 0x00000003, 0, kC}, {0x80000001, kN + kC}},
    {0xE1B00062, "movs r0, r2, rrx", {0, 0x00000002, 0}, {1, 0}},
    {0xE1B00312, "movs r0, r2, lsl r3", {0, 1, 0, kC}, {1, kC}},
    {0xE1B00312, "movs r0, r2, lsl r3", {0, 3, 31}, {kMin, kN + kC}},
    {0xE1B00312, "movs r0, r2, lsl r3", {0, 3, 32}, {0, kZ + kC}},
    {0xE1B00312, "movs r0, r2, lsl r3", {0, 3, 33, kC}, {0, kZ}},
    {0xE1B00312, "movs r0, r2, lsl r3", {0, 3, 0x101}, {6, 0}},
    {0xE1B00332, "movs r0, r2, lsr r3", {0, kMin, 32}, {0, kZ + kC}},
    {0xE1B00332, "movs r0, r2, lsr r3", {0, kMin, 33, kC}, {0, kZ}},
    {0xE1B00332, "movs r0, r2, lsr r3", {0, 6, 2}, {1, kC}},
    {0xE1B00352, "movs r0, r2, asr r3", {0, kMin, 200}, {kOnes, kN + kC}},
    {0xE1B00352, "movs r0, r2, asr r3", {0, kMax, 32, kC}, {0, kZ}},
    {0xE1B00372, "movs r0, r2, ror r3", {0, 0x80000001, 32}, {0x80000001, kN + kC}},
    {0xE1B00372, "movs r0, r2, ror r3", {0, 0x12, 0xFFFFFF04, kC}, {0x20000001, 0}},
    {0xE1B00372, "movs r0, r2, ror r3", {0, 1, 0x100, 0}, {1, 0}},
    // arithmetic: C is the carry out, or for a difference that there was no borrow
    {0xE0810002, "add r0, r1, r2", {kMax, 1, 0, kZ}, {kMin, kZ}},
    {0xE0910002, "adds r0, r1, r2", {kMax, 1}, {kMin, kN + kV}},
    {0xE0910002, "adds r0, r1, r2", {kOnes, 1, 0, kV}, {0, kZ + kC}},
    {0xE0910002, "adds r0, r1, r2", {kMin, kMin}, {0, kZ + kC + kV}},
    {0xE0910202, "adds r0, r1, r2, lsl #4", {1, 0x10}, {0x101, 0}},
    {0xE0B10002, "adcs r0, r1, r2", {kOnes, 0, 0, kC}, {0, kZ + kC}},
    {0xE0B10002, "adcs r0, r1, r2", {kOnes, kOnes, 0, kC}, {kOnes, kN + kC}},
    {0xE0B10002, "adcs r0, r1, r2", {kMax, 0, 0, kC}, {kMin, kN + kV}},
    {0xE0B10002, "adcs r0, r1, r2", {1, 2}, {3, 0}},
    {0xE0510002, "subs r0, r1, r2", {3, 1}, {2, kC}},
    {0xE0510002, "subs r0, r1, r2", {1, 3, 0, kC}, {0xFFFFFFFE, kN}},
    {0xE0510002, "subs r0, r1, r2", {kMin, 1}, {kMax, kC + kV}},
    {0xE0510002, "subs r0, r1, r2", {0, 0}, {0, kZ + kC}},
    {0xE0510002, "subs r0, r1, r2", {0, kMin}, {kMin, kN + kV}},
    {0xE0710002, "rsbs r0, r1, r2", {1, 3}, {2, kC}},
    {0xE2710000, "rsbs r0, r1, #0", {5}, {0xFFFFFFFB, kN}},
    {0xE0D10002, "sbcs r0, r1, r2", {5, 5}, {kOnes, kN}},
    {0xE0D10002, "sbcs r0, r1, r2", {5, 5, 0, kC}, {0, kZ + kC}},
    {0xE0D10002, "sbcs r0, r1, r2", {kMin, 0}, {kMax, kC + kV}},
    {0xE0F10002, "rscs r0, r1, r2", {5, 7}, {1, kC}},
    {0xE0E10002, "rsc r0, r1, r2", {5, 7, 0, kC}, {2, kC}},
    {0xE1510002, "cmp r1, r2", {4, 5, 0, kC}, {0, kN}},
    {0xE1710002, "cmn r1, r2", {kOnes, 1}, {0, kZ + kC}},
    {0xE0410002, "sub r0, r1, r2", {1, 3, 0, kC}, {0xFFFFFFFE, kC}},
    {0xE3080123, "movw r0, #0x8123", {0}, {0x8123}},
    {0xE3480123, "movt r0, #0x8123", {0, 0, 0, 0, 0x55556666}, {0x81236666}},
    // multiplies: S sets N and Z only
    {0xE0000291, "mul r0, r1, r2", {0x10001, 0x10001}, {0x20001}},
    {0xE0100291, "muls r0, r1, r2", {0x10000, 0x10000, 0, kC + kV}, {0, kZ + kC + kV}},
    {0xE0303291, "mlas r0, r1, r2, r3", {kOnes, 3, 1}, {0xFFFFFFFE, kN}},
    {0xE0603291, "mls r0, r1, r2, r3", {3, 4, 10}, {0xFFFFFFFE}},
    {0xE0803291, "umull r3, r0, r1, r2", {kOnes, kOnes}, {0xFFFFFFFE, 0, 1}},
    {0xE0C03291, "smull r3, r0, r1, r2", {kOnes, 2}, {kOnes, 0, 0xFFFFFFFE}},
    {0xE0D03291, "smulls r3, r0, r1, r2", {kOnes, 0, 0, kC}, {0, kZ + kC, 0}},
    {0xE0903291, "umulls r3, r0, r1, r2", {kMin, 1}, {0, 0, kMin}},
    {0xE0A03291, "umlal r3, r0, r1, r2", {kOnes, 2, 2, 0, 5}, {7, 0, 0}},
    {0xE0F03291, "smlals r3, r0, r1, r2", {kOnes, 1, 0, 0, 0}, {kOnes, kN, kOnes}},
    {0xE0403291, "umaal r3, r0, r1, r2", {kOnes, kOnes, kOnes, 0, kOnes}, {kOnes, 0, kOnes}},
    // halves: b the low one, t the high; Q when an accumulation overflows
    {0xE1600281, "smulbb r0, r1, r2", {0x0005FFFF, 0x00070003}, {0xFFFFFFFD}},
    {0xE16002A1, "smultb r0, r1, r2", {0x0005FFFF, 0x00070003}, {15}},
    {0xE16002C1, "smulbt r0, r1, r2", {0x0005FFFF, 0x00070003}, {0xFFFFFFF9}},
    {0xE16002E1, "smultt r0, r1, r2", {0x0005FFFF, 0x00070003}, {35}},
    {0xE1003281, "smlabb r0, r1, r2, r3", {1, 1, kMax}, {kMin, kQ}},
    {0xE1003281, "smlabb r0, r1, r2, r3", {2, 3, 4, kQ}, {10, kQ}},
    {0xE12002A1, "smulwb r0, r1, r2", {kOnes, 1}, {kOnes}},
    {0xE12002E1, "smulwt r0, r1, r2", {0x00020000, 0x00030000}, {6}},
    {0xE1203281, "smlawb r0, r1, r2, r3", {0x00010000, 1, kMax}, {kMin, kQ}},
    {0xE14032A1, "smlaltb r3, r0, r1, r2", {0xFFFF0000, 1, 0, 0, 0}, {kOnes, 0, kOnes}},
    {0xE700F211, "smuad r0, r1, r2", {0x80008000, 0x80008000}, {kMin, kQ}},
    {0xE700F231, "smuadx r0, r1, r2", {0x00020003, 0x00050007}, {29}},
    {0xE700F251, "smusd r0, r1, r2", {0x00020003, 0x00050007}, {11}},
    {0xE700F271, "smusdx r0, r1, r2", {0x00020003, 0x00050007}, {1}},
    {0xE7003211, "smlad r0, r1, r2, r3", {0x00020003, 0x00050007, 100}, {131}},
    {0xE7003211, "smlad r0, r1, r2, r3", {0x80008000, 0x80008000, kOnes}, {kMax}},
    {0xE7003251, "smlsd r0, r1, r2, r3", {0x00020003, 0x00050007, kMax}, {0x8000000A, kQ}},
    {0xE7403211, "smlald r3, r0, r1, r2", {0x00020003, 0x00050007, kOnes, 0, 1}, {2, 0, 30}},
    {0xE7403251, "smlsld r3, r0, r1, r2", {0x00050007, 0x00020001, 0, 0, 0}, {kOnes, 0, 0xFFFFFFFD}},
    {0xE750F211, "smmul r0, r1, r2", {0x40000000, 2}, {0}},
    {0xE750F231, "smmulr r0, r1, r2", {0x40000000, 2}, {1}},
    {0xE7503211, "smmla r0, r1, r2, r3", {kMin, 2, 5}, {4}},
    {0xE75032D1, "smmls r0, r1, r2, r3", {1, 1, 5}, {4}},
    {0xE75032F1, "smmlsr r0, r1, r2, r3", {1, 1, 5}, {5}},
    // saturation: Q says that it happened, and stays
    {0xE1010052, "qadd r0, r2, r1", {1, kMax}, {kMax, kQ}},
    {0xE1010052, "qadd r0, r2, r1", {kOnes, kMin}, {kMin, kQ}},
    {0xE1010052, "qadd r0, r2, r1", {1, 2, 0, kQ}, {3, kQ}},
    {0xE1210052, "qsub r0, r2, r1", {1, kMin}, {kMin, kQ}},
    {0xE1210052, "qsub r0, r2, r1", {1, 3}, {2}},
    {0xE1410052, "qdadd r0, r2, r1", {0x40000000, kOnes}, {0x7FFFFFFE, kQ}},
    {0xE1410052, "qdadd r0, r2, r1", {3, 1}, {7}},
    {0xE1610052, "qdsub r0, r2, r1", {3, 1}, {0xFFFFFFFB}},
    {0xE1610052, "qdsub r0, r2, r1", {0xC0000000, 0}, {kMax, kQ}},
    {0xE6A70012, "ssat r0, #8, r2", {0, 128}, {127, kQ}},
    {0xE6A70012, "ssat r0, #8, r2", {0, 0xFFFFFF7F}, {0xFFFFFF80, kQ}},
    {0xE6A70012, "ssat r0, #8, r2", {0, 0xFFFFFF80}, {0xFFFFFF80}},
    {0xE6BF0012, "ssat r0, #32, r2", {0, kMin}, {kMin}},
    {0xE6A30252, "ssat r0, #4, r2, asr #4", {0, 0x70}, {7}},
    {0xE6E80012, "usat r0, #8, r2", {0, 256}, {255, kQ}},
    {0xE6E80012, "usat r0, #8, r2", {0, kOnes}, {0, kQ}},
    {0xE6E00012, "usat r0, #0, r2", {0, 0}, {0}},
    {0xE6FF0092, "usat r0, #31, r2, lsl #1", {0, 0x3FFFFFFF}, {0x7FFFFFFE}},
    {0xE6A30F32, "ssat16 r0, #4, r2", {0, 0x0009FFF0}, {0x0007FFF8, kQ}},
    {0xE6E40F32, "usat16 r0, #4, r2", {0, 0x000FFFF0}, {0x000F0000, kQ}},
    // in parallel: GE is, of a signed one, that it is not negative; of an unsigned one, a carry or no borrow
    {0xE6110F12, "sadd16 r0, r1, r2", {0x7FFF0001, 0x0001FFFE}, {0x8000FFFF, kGe2 + kGe3}},
    {0xE6110F92, "sadd8 r0, r1, r2", {0x7F01FF80, 0x01010180}, {0x80020000, kGe1 + kGe2 + kGe3}},
    {0xE6110F72, "ssub16 r0, r1, r2", {0x00050001, 0x00030002}, {0x0002FFFF, kGe2 + kGe3}},
    {0xE6110FF2, "ssub8 r0, r1, r2", {0x00050001, 0x00030002, 0, kGe0 + kC}, {0x000200FF, kGe1 + kGe2 + kGe3 + kC}},
    {0xE6510F12, "uadd16 r0, r1, r2", {0xFFFF0001, 0x0001FFFE}, {0x0000FFFF, kGe2 + kGe3}},
    {0xE6510F92, "uadd8 r0, r1, r2", {0xFF80FF01, 0x01800001}, {0x0000FF02, kGe2 + kGe3}},
    {0xE6510F72, "usub16 r0, r1, r2", {0x00050001, 0x00050002}, {0x0000FFFF, kGe2 + kGe3}},
    {0xE6510FF2, "usub8 r0, r1, r2", {0x05000001, 0x05010002}, {0x00FF00FF, kGe1 + kGe3}},
    {0xE6110F32, "sasx r0, r1, r2", {0x00010002, 0x00030004}, {0x0005FFFF, kGe2 + kGe3}},
    {0xE6110F52, "ssax r0, r1, r2", {0x00010002, 0x00030004}, {0xFFFD0005, kGe0 + kGe1}},
    {0xE6510F32, "uasx r0, r1, r2", {0xFFFF0003, 0x00030001}, {0x00000000, kGe0 + kGe1 + kGe2 + kGe3}},
    {0xE6510F52, "usax r0, r1, r2", {0x00010002, 0x00030004}, {0xFFFD0005}},
    {0xE6210F12, "qadd16 r0, r1, r2", {0x7FFF8000, 0x0001FFFF, 0, kGe0}, {0x7FFF8000, kGe0}},
    {0xE6210FF2, "qsub8 r0, r1, r2", {0x807F0005, 0x01FF0003}, {0x807F0002}},
    {0xE6610F92, "uqadd8 r0, r1, r2", {0xFF010203, 0x01010101}, {0xFF020304}},
    {0xE6610F72, "uqsub16 r0, r1, r2", {0x00010005, 0x00020003}, {0x00000002}},
    {0xE6310F12, "shadd16 r0, r1, r2", {kMax, 0x7FFF0000}, {kMax}},
    {0xE6310FF2, "shsub8 r0, r1, r2", {0x80000301, 0x7F000100}, {0x80000100}},
    {0xE6710F92, "uhadd8 r0, r1, r2", {0xFF010000, 0xFF020000}, {0xFF010000}},
    {0xE6710F72, "uhsub16 r0, r1, r2", {0x00000004, 0x00010002}, {0xFFFF0001}},
    {0xE6810FB2, "sel r0, r1, r2", {0x11223344, 0x55667788, 0, kGe0 + kGe2}, {0x55227744, kGe0 + kGe2}},
    {0xE780F211, "usad8 r0, r1, r2", {0x01FF0010, 0x02000110}, {257}},
    {0xE7803211, "usada8 r0, r1, r2, r3", {0x01FF0010, 0x02000110, 1000}, {1257}},
    // parts of a word
    {0xE16F0F12, "clz r0, r2", {0, 0}, {32}},
    {0xE16F0F12, "clz r0, r2", {0, 0x00010000}, {15}},
    {0xE6BF0F32, "rev r0, r2", {0, 0x12345678}, {0x78563412}},
    {0xE6BF0FB2, "rev16 r0, r2", {0, 0x12345678}, {0x34127856}},
    {0xE6FF0FB2, "revsh r0, r2", {0, 0x12345680}, {0xFFFF8056}},
    {0xE6FF0F32, "rbit r0, r2", {0, 0x80000006}, {0x60000001}},
    {0xE6810412, "pkhbt r0, r1, r2, lsl #8", {0x11112222, 0x33445566}, {0x44552222}},
    {0xE6810452, "pkhtb r0, r1, r2, asr #8", {0x11112222, 0x33445566}, {0x11114455}},
    {0xE6AF0072, "sxtb r0, r2", {0, 0x12345680}, {0xFFFFFF80}},
    {0xE6BF0472, "sxth r0, r2, ror #8", {0, 0x12800034}, {0xFFFF8000}},
    {0xE6EF0C72, "uxtb r0, r2, ror #24", {0, 0x12345680}, {0x12}},
    {0xE6FF0072, "uxth r0, r2", {0, 0x12348000}, {0x8000}},
    {0xE6A10072, "sxtab r0, r1, r2", {10, 0xFF}, {9}},
    {0xE6B10072, "sxtah r0, r1, r2", {0x10000, 0x8000}, {0x8000}},
    {0xE6E10072, "uxtab r0, r1, r2", {10, 0xFF}, {265}},
    {0xE6F10072, "uxtah r0, r1, r2", {10, kOnes}, {0x10009}},
    {0xE68F0072, "sxtb16 r0, r2", {0, 0x007F0080}, {0x007FFF80}},
    {0xE6810072, "sxtab16 r0, r1, r2", {0x00010001, 0x00FF00FF}, {0}},
    {0xE6CF0472, "uxtb16 r0, r2, ror #8", {0, 0x12345678}, {0x00120056}},
    {0xE6C10072, "uxtab16 r0, r1, r2", {kOnes, 0x00010002}, {0x00000001}},
    {0xE7CB021F, "bfc r0, #4, #8", {0, 0, 0, 0, kOnes}, {0xFFFFF00F}},
    {0xE7CB0411, "bfi r0, r1, #8, #4", {0xFFFFFFF5, 0, 0, 0, kOnes}, {0xFFFFF5FF}},
    {0xE7A30251, "sbfx r0, r1, #4, #4", {0x80}, {0xFFFFFFF8}},
    {0xE7BF0051, "sbfx r0, r1, #0, #32", {0x80000001}, {0x80000001}},
    {0xE7E30251, "ubfx r0, r1, #4, #4", {0xFFFFFF8F}, {8}},
    {0xE7E00FD1, "ubfx r0, r1, #31, #1", {kMin}, {1}},
});
constexpr auto kThumb = std::to_array<OnRegisters>({
    {0x1888, "adds r0, r1, r2", {kMax, 1}, {kMin, kN + kV}},
    {0xEA610002, "orn r0, r1, r2", {0x0000000F, 0xFFFF00FF}, {0x0000FF0F}},
    {0xF0710000, "orns r0, r1, #0", {0, 0, 0, kC}, {kOnes, kN + kC}},
    {0xF10110AB, "add.w r0, r1, #0x00AB00AB", {1}, {0x00AB00AC}},
    {0xF05F4000, "movs.w r0, #0x80000000", {0}, {kMin, kN + kC}},
    {0xF60170FF, "addw r0, r1, #0xFFF", {1}, {0x1000}},
    {0xEBA10082, "sub.w r0, r1, r2, lsl #2", {100, 5}, {80}},
    {0xFA12F003, "lsls.w r0, r2, r3", {0, 3, 32}, {0, kZ + kC}},
});

// Memory is 80 81 82 ...
constexpr auto kLoads = std::to_array<LoadVector>({
    {0xE5910004, "ldr r0, [r1, #4]", {4}, {0x8B8A8988, 4}},
    {0xE5B10004, "ldr r0, [r1, #4]!", {4}, {0x8B8A8988, 8}},
    {0xE4910004, "ldr r0, [r1], #4", {4}, {0x87868584, 8}},
    {0xE5110003, "ldr r0, [r1, #-3]", {8}, {0x88878685, 8}},
    {0xE7910102, "ldr r0, [r1, r2, lsl #2]", {4, 1}, {0x8B8A8988, 4}},
    {0xE7110002, "ldr r0, [r1, -r2]", {8, 4}, {0x87868584, 8}},
    {0xE6110002, "ldr r0, [r1], -r2", {8, 4}, {0x8B8A8988, 4}},
    {0xE5D10001, "ldrb r0, [r1, #1]", {4}, {0x85, 4}},
    {0xE1D100D1, "ldrsb r0, [r1, #1]", {4}, {0xFFFFFF85, 4}},
    {0xE1B100B2, "ldrh r0, [r1, r2]!", {4, 2}, {0x8786, 6}},
    {0xE1D100F2, "ldrsh r0, [r1, #2]", {4}, {0xFFFF8786, 4}},
    {0xE1E120D4, "ldrd r2, r3, [r1, #4]!", {4}, {0, 8, 0x8B8A8988, 0x8F8E8D8C}},
    {0xE891000D, "ldmia r1, {r0, r2, r3}", {4}, {0x87868584, 4, 0x8B8A8988, 0x8F8E8D8C}},
    {0xE9B10005, "ldmib r1!, {r0, r2}", {4}, {0x8B8A8988, 12, 0x8F8E8D8C, 0}},
    {0xE8110005, "ldmda r1, {r0, r2}", {8}, {0x87868584, 8, 0x8B8A8988, 0}},
    {0xE9310005, "ldmdb r1!, {r0, r2}", {12}, {0x87868584, 4, 0x8B8A8988, 0}},
    {0xE8910003, "ldm r1, {r0, r1}", {4}, {0x87868584, 0x8B8A8988}},
    {0xE1910F9F, "ldrex r0, [r1]", {8}, {0x8B8A8988, 8}},
    {0xE1D10F9F, "ldrexb r0, [r1]", {9}, {0x89, 9}},
    {0xE1F10F9F, "ldrexh r0, [r1]", {10}, {0x8B8A, 10}},
    {0xE1B12F9F, "ldrexd r2, r3, [r1]", {8}, {0, 8, 0x8B8A8988, 0x8F8E8D8C}},
    {0xE1010092, "swp r0, r2, [r1]", {4, 7}, {0x87868584, 4, 7, 0}},
    {0xE1410092, "swpb r0, r2, [r1]", {5, 7}, {0x85, 5, 7, 0}},
});
// r0 is 0x11223344
constexpr auto kStores = std::to_array<StoreVector>({
    {0xE5810004, "str r0, [r1, #4]", {4}, {0x11223344, 4}},
    {0xE5210004, "str r0, [r1, #-4]!", {12}, {0x11223344, 8}},
    {0xE4810004, "str r0, [r1], #4", {8}, {0x11223344, 12}},
    {0xE7810082, "str r0, [r1, r2, lsl #1]", {4, 2}, {0x11223344, 4}},
    {0xE5A11004, "str r1, [r1, #4]!", {4}, {4, 8}},
    {0xE5C10001, "strb r0, [r1, #1]", {8}, {0x8B8A4488, 8}},
    {0xE1A100B2, "strh r0, [r1, r2]!", {8, 2}, {0x33448988, 10}},
    {0xE0C120F8, "strd r2, r3, [r1], #8", {4, 5, 6}, {6, 12}},
    {0xE881000C, "stmia r1, {r2, r3}", {4, 5, 6}, {6, 4}},
    {0xE8A1000C, "stmia r1!, {r2, r3}", {8, 5, 6}, {5, 16}},
    {0xE9A1000C, "stmib r1!, {r2, r3}", {4, 5, 6}, {5, 12}},
    {0xE821000C, "stmda r1!, {r2, r3}", {8, 5, 6}, {6, 0}},
    {0xE921000C, "stmdb r1!, {r2, r3}", {12, 5, 6}, {6, 4}},
    {0xE1013090, "swp r3, r0, [r1]", {8}, {0x11223344, 8}},
    {0xE1413090, "swpb r3, r0, [r1]", {11}, {0x448A8988, 11}},
});

// At 0x1000, with 0x3000 in LR; and at 0x28 in memory there is 0x4000, then 0x5001, which SP points at.
constexpr auto kArmBranches = std::to_array<BranchVector>({
    {0xEA00003E, "b .+0x100", {0}, {0x1100}},
    {0xEAFFFFBE, "b .-0x100", {0}, {0xF00}},
    {0xEB00003E, "bl .+0x100", {0}, {0x1100, 0x1004}},
    {0xFA00003E, "blx .+0x100", {0}, {0x1101, 0x1004}},
    {0xFB00003E, "blx .+0x102", {0}, {0x1103, 0x1004}},
    {0xE12FFF11, "bx r1", {0x2000}, {0x2000}},
    {0xE12FFF11, "bx r1", {0x2001}, {0x2001}},
    {0xE12FFF31, "blx r1", {0x2001}, {0x2001, 0x1004}},
    {0xE12FFF3E, "blx lr", {0}, {0x3000, 0x1004}},
    {0xE12FFF1E, "bx lr", {0}, {0x3000}},
    {0xE1A0F001, "mov pc, r1", {0x2001}, {0x2001}},
    {0xE08FF101, "add pc, pc, r1, lsl #2", {3}, {0x1014}},
    {0xE591F000, "ldr pc, [r1]", {0x28}, {0x4000}},
    {0xE591F000, "ldr pc, [r1]", {0x2C}, {0x5001}},
    {0xE49DF004, "pop {pc}", {0}, {0x5001}},
});
constexpr auto kThumbBranches = std::to_array<BranchVector>({
    {0xF000E880, "blx .+0x104", {0}, {0x1104, 0x1005}},
    {0x47F0, "blx lr", {0}, {0x3000, 0x1003}},
    {0xF000B87E, "b .+0x100", {0}, {0x1101}},
    {0xF000F87E, "bl .+0x100", {0}, {0x1101, 0x1005}},
    {0x4708, "bx r1", {0x2000}, {0x2000}},
    {0x4788, "blx r1", {0x2001}, {0x2001, 0x1003}},
    {0x468F, "mov pc, r1", {0x2000}, {0x2001}},
    {0x448F, "add pc, r1", {0x10}, {0x1015}},
    {0xB171, "cbz r1, .+0x20", {0}, {0x1021}},
    {0xB171, "cbz r1, .+0x20", {1}, {0x1003}},
    {0xB971, "cbnz r1, .+0x20", {1}, {0x1021}},
    {0xB971, "cbnz r1, .+0x20", {0}, {0x1003}},
    {0xE8DFF001, "tbb [pc, r1]", {0}, {0x110D}},
    {0xE8D2F001, "tbb [r2, r1]", {1, 4}, {0x110F}},
    {0xE8D2F011, "tbh [r2, r1, lsl #1]", {1, 4}, {0x11F11}},
    {0xBD00, "pop {pc}", {0}, {0x5001}},
});

struct Bytes {
    std::array<uint8_t, 64> bytes = [] {
        std::array<uint8_t, 64> all{};
        for (size_t k = 0; k < all.size(); ++k) {
            all[k] = uint8_t(0x80 + k);
        }
        return all;
    }();
    unsigned accesses = 0;
    unsigned fails_at = ~0u;  // which access is refused
    bool user = false;        // what the last one was made as
    bool held = false;
    uint32_t marked = 0;

    uint32_t word(uint32_t a) const { return get(a, 4); }
    uint32_t get(uint32_t a, unsigned size) const {
        uint32_t v = 0;
        for (unsigned k = 0; k < size; ++k) {
            v |= uint32_t{bytes[(a + k) % 64]} << (8 * k);
        }
        return v;
    }
    void put(uint32_t a, unsigned size, uint32_t v) {
        for (unsigned k = 0; k < size; ++k) {
            bytes[(a + k) % 64] = uint8_t(v >> (8 * k));
        }
    }
    Fault access(bool as_user) {
        user = as_user;
        return accesses++ == fails_at ? Fault{fs::kPermissionPage, 0} : Fault{};
    }
    Fault load(uint32_t a, unsigned size, uint32_t* v, bool as_user) {
        *v = get(a, size);
        return access(as_user);
    }
    Fault store(uint32_t a, unsigned size, uint32_t v, bool as_user) {
        const Fault f = access(as_user);
        if (!f) {
            put(a, size, v);
        }
        return f;
    }
    Fault exclusive_mark(uint32_t a, unsigned) {
        held = true;
        marked = a;
        return {};
    }
    Fault exclusive_check(uint32_t a, unsigned, bool* pass) {
        *pass = held && marked == a;
        held = false;
        return {};
    }
    void exclusive_clear() { held = false; }
    void privilege_changed() const {}
    Stop on_exception(Vector, uint32_t) const { return {}; }
};

CpuState state(const In& in, bool thumb) {
    CpuState s;
    s.r = {in.r0, in.r1, in.r2, in.r3};
    s.r[13] = 0x2C;
    s.r[14] = 0x3000;
    s.r[15] = 0xBAD;  // the PC is not there
    s.cpsr = uint32_t(Mode::Svc) | in.flags | (thumb ? kCpsrT : 0);
    s.cp15.sctlr &= ~kSctlrA;
    return s;
}
Insn decoded(uint32_t word, bool thumb) {
    return !thumb             ? decode_arm(word)
           : word > 0xFFFF ? decode_thumb(uint16_t(word >> 16), uint16_t(word))
                              : decode_thumb(uint16_t(word), 0);
}
// Whether it went on to its end
bool run(CpuState& s, Bytes& m, uint32_t word, bool in_it = false, uint32_t at = 0x1000) {
    const Insn in = decoded(word, s.thumb());
    s.pc = at + in.length;
    Interp<Bytes> d{s, m, at, s.thumb(), in_it, s.cpsr};
    return has_shared_semantics(in) && perform(d, in) && !d.stopped();
}

void hold(bool ok, const char* text, const char* what) {
    if (!ok) {
        mctest::check(false, std::string(text) + ": " + what);
    }
}
void check(std::span<const OnRegisters> vectors, bool thumb) {
    for (const auto& [word, text, in, out] : vectors) {
        CpuState s = state(in, thumb);
        Bytes m;
        hold(run(s, m, word), text, "it did not end");
        hold(s.r[0] == out.r0, text, "r0");
        hold(s.r[1] == in.r1 && s.r[2] == in.r2, text, "r1 and r2 are only read");
        hold(s.r[3] == (out.r3 == kAsItWas ? in.r3 : out.r3), text, "r3");
        hold((s.cpsr & kFlags) == out.flags, text, "the flags");
    }
}

}  // namespace

TEST(arithmetic_is_the_manuals) {
    check(kArm, false);
    check(kThumb, true);
}

TEST(short_thumb_instructions_leave_the_flags_alone_in_an_it_block) {
    CpuState s = state({kMax, 1, 0, kC}, true);
    Bytes m;
    CHECK(run(s, m, 0x1888, true));  // add r0, r1, r2
    CHECK_EQ(s.r[0], kMin);
    CHECK_EQ(s.cpsr & kFlags, kC);
}

TEST(loads) {
    for (const auto& [word, text, in, out] : kLoads) {
        CpuState s = state(in, false);
        Bytes m;
        hold(run(s, m, word) && !m.user, text, "it did not end");
        hold(s.r[0] == out.r0 && s.r[1] == out.r1, text, "r0 or r1");
        hold(s.r[2] == (out.r2 == kAsItWas ? in.r2 : out.r2), text, "r2");
        hold(s.r[3] == (out.r3 == kAsItWas ? in.r3 : out.r3), text, "r3");
    }
}

TEST(the_pc_as_a_base_is_aligned) {
    for (const uint32_t at : {0x1000u, 0x1002u}) {
        CpuState s = state({}, true);
        Bytes m;
        CHECK(run(s, m, 0x4801, false, at));  // ldr r0, [pc, #4]
        CHECK_EQ(s.r[0], 0x8B8A8988u);
        CHECK(run(s, m, 0xA001, false, at));  // adr r0, .+8
        CHECK_EQ(s.r[0], 0x1008u);
        CHECK(run(s, m, 0x4678, false, at));  // mov r0, pc
        CHECK_EQ(s.r[0], at + 4);
    }
}

TEST(stores) {
    for (const auto& [word, text, in, out] : kStores) {
        CpuState s = state({in.r1, in.r2, in.r3, 0, 0x11223344}, false);
        Bytes m;
        hold(run(s, m, word) && !m.user, text, "it did not end");
        hold(m.word(8) == out.at_8, text, "what is in memory");
        hold(s.r[1] == out.r1 && s.r[0] == 0x11223344, text, "a register");
        hold(m.word(16) == 0x93929190, text, "what is after it");
    }
}

// Whichever of its accesses is refused, for the handler to run the instruction again.
TEST(one_that_faults_leaves_the_registers_as_they_were) {
    unsigned tried = 0;
    const auto refuse_each = [&tried](uint32_t word, const char* text, const In& in) {
        for (unsigned access = 0;; ++access) {
            CpuState s = state(in, false);
            const auto before = s.r;
            Bytes m;
            m.fails_at = access;
            const bool ended = run(s, m, word);
            if (m.accesses <= access) {
                return;
            }
            ++tried;
            hold(!ended && s.mode() == uint32_t(Mode::Abt) && s.pc % 0x20 == 0x10, text, "it was not aborted");
            hold(s.r[14] == 0x1008, text, "where the handler returns to");
            for (size_t n = 0; n < 13; ++n) {
                hold(s.r[n] == before[n], text, "a register");
            }
        }
    };
    for (const auto& v : kLoads) {
        refuse_each(v.word, v.text, v.in);
    }
    for (const auto& v : kStores) {
        refuse_each(v.word, v.text, v.in);
    }
    CHECK(tried > kLoads.size() + kStores.size());
}

TEST(an_alignment_that_is_asked_for) {
    const auto aborted = [](uint32_t word, uint32_t ea, bool checked) {
        CpuState s = state({ea}, false);
        s.cp15.sctlr |= checked ? kSctlrA : 0;
        Bytes m;
        const bool ended = run(s, m, word);
        CHECK_EQ(m.accesses == 0, !ended);
        return !ended && s.cp15.dfar == ea && (s.cp15.dfsr & 0xF) == fs::kAlignment;
    };
    constexpr uint32_t kLdr = 0xE5910000, kLdrh = 0xE1D100B0, kLdrb = 0xE5D10000, kLdrd = 0xE1C120D0, kLdm = 0xE891000D,
                       kLdrex = 0xE1910F9F, kLdrexd = 0xE1B12F9F, kLdrexb = 0xE1D10F9F;
    CHECK(!aborted(kLdr, 6, false) && aborted(kLdr, 6, true) && !aborted(kLdr, 4, true));
    CHECK(!aborted(kLdrh, 5, false) && aborted(kLdrh, 5, true) && !aborted(kLdrh, 6, true));
    CHECK(!aborted(kLdrb, 5, true));
    for (const uint32_t always : {kLdrd, kLdm, kLdrex, kLdrexd}) {
        CHECK(aborted(always, 6, false));
        CHECK(!aborted(always, 8, false));
    }
    CHECK(aborted(kLdrexd, 4, false) && !aborted(kLdrexb, 5, false));
}

TEST(unprivileged_accesses) {
    CpuState s = state({4, 8}, false);
    Bytes m;
    CHECK(run(s, m, 0xE4B10000) && m.user);  // ldrt r0, [r1]
    CHECK(run(s, m, 0xE4A20000) && m.user);  // strt r0, [r2]
    CHECK_EQ(m.word(8), 0x87868584u);
}

TEST(a_store_is_exclusive_or_not_done) {
    CpuState s = state({8, 1, 2}, false);
    Bytes m;
    CHECK(run(s, m, 0xE1810F92));  // strex r0, r2, [r1]
    CHECK_EQ(s.r[0], 1u);
    CHECK_EQ(m.word(8), 0x8B8A8988u);
    CHECK(run(s, m, 0xE1910F9F) && run(s, m, 0xE1810F92));  // ldrex r0, [r1], and again
    CHECK_EQ(s.r[0], 0u);
    CHECK_EQ(m.word(8), 1u);
    CHECK(run(s, m, 0xE1810F92));  // the claim went with it
    CHECK_EQ(s.r[0], 1u);
    CHECK(run(s, m, 0xE1910F9F) && run(s, m, 0xE1A10F92));  // strexd r0, r2, r3, [r1]
    CHECK_EQ(s.r[0], 0u);
    CHECK_EQ(m.word(12), 2u);
}

TEST(branches) {
    for (const bool thumb : {false, true}) {
        for (const auto& [word, text, in, out] : thumb ? std::span<const BranchVector>(kThumbBranches) : kArmBranches) {
            CpuState s = state(in, thumb);
            Bytes m;
            m.put(0x28, 4, 0x4000);
            m.put(0x2C, 4, 0x5001);
            hold(run(s, m, word), text, "it did not end");
            hold((s.pc | (s.thumb() ? 1u : 0u)) == out.to, text, "where it goes");
            hold(s.r[14] == out.lr, text, "LR");
        }
    }
}

TEST(a_return_from_an_exception) {
    CpuState s = state({}, false);
    s.r[14] = 0x2002;
    s.current_spsr() = uint32_t(Mode::Usr) | kCpsrT | kZ;
    Bytes m;
    m.held = true;
    CHECK(run(s, m, 0xE1B0F00E));  // movs pc, lr
    CHECK_EQ(s.pc, 0x2002u);
    CHECK_EQ(s.cpsr, uint32_t(Mode::Usr) | kCpsrT | kZ);
    CHECK(!m.held);
    s = state({}, false);
    s.cpsr = uint32_t(Mode::Sys);
    CHECK(!run(s, m, 0xE1B0F00E));  // there is no SPSR
    CHECK_EQ(s.mode(), uint32_t(Mode::Und));
}

TEST(what_is_not_shared_is_left_alone) {
    for (const uint32_t word : {0xE8D18000u, 0xE8D10001u, 0xE8C10001u, 0xEF000000u, 0xEE010F10u, 0xE10F0000u,
                                0xEE300A00u, 0xF2000840u}) {  // ldm r1, {pc}^; ldm and stm r1, {r0}^; svc; mcr; ...
        CpuState s = state({4}, false);
        Bytes m;
        CHECK(!has_shared_semantics(decode_arm(word)));
        Interp<Bytes> d{s, m, 0x1000, false, false, s.cpsr};
        CHECK(!perform(d, decode_arm(word)));
        CHECK_EQ(m.accesses, 0u);
    }
}

TEST(every_operation_lifts_to_what_the_interpreter_does) {
    std::mt19937 random(20261227);
    const auto pair = std::make_unique<sim::armv7::test::Pair>(random);
    size_t failed = 0;
    std::array<unsigned, size_t(Op::Count_)> tried{};
    for (uint32_t round = 0; round < 3'000'000; ++round) {
        const bool thumb = round % 2 != 0;
        const auto word = uint32_t(random());
        // (half of the Thumb ones of 32 bits, and few of the coprocessors')
        const uint32_t first = (word >> 16) | (round % 4 == 1 ? 0xE800u : 0u);
        const Insn in = thumb ? decode_thumb(uint16_t(first), uint16_t(word)) : decode_arm(word);
        if (!has_shared_semantics(in) || ++tried[size_t(in.op)] > 6000) {
            continue;
        }
        Around around;
        if (thumb && in.op != Op::B && random() % 2 == 0) {
            around.it = uint8_t(random() % 15);
        }
        pair->shuffle(random, thumb);
        const uint32_t pc = uint32_t(random()) & (thumb ? ~1u : ~3u);
        const char* const what = pair->difference(pc, in, around);
        if (what[0] != '\0' && failed++ < 10) {
            mctest::check(false, disassemble(in, pc) + ": " + what);
        }
    }
    CHECK_EQ(failed, size_t{0});
    for (size_t op = 0; op < tried.size(); ++op) {
        Insn in;
        in.op = Op(op);
        if (has_shared_semantics(in) && tried[op] == 0) {
            mctest::check(false, disassemble(in, 0) + " was not tried");
        }
    }
}

namespace {

using sim::pcode::OpCode;

sim::pcode::Op last(uint32_t word, bool thumb = false, const Around& around = {}) {
    const auto block = lift(0x1000, decoded(word, thumb), around);
    return block && !block->ops().empty() ? block->ops().back() : sim::pcode::Op{};
}
bool tells(const sim::pcode::Op& op, UserOp what, uint32_t first = 0) {
    return op.code == OpCode::CallOther && op.in[0].offset == uint32_t(what) && op.in[1].offset == first;
}

}  // namespace

TEST(where_control_goes_as_the_decompiler_shows_it) {
    CHECK(last(0xEB00003E).code == OpCode::Call);              // bl
    CHECK(last(0x1A00003E).code == OpCode::CBranch);           // bne
    CHECK(last(0xE12FFF1E).code == OpCode::Return);            // bx lr
    CHECK(last(0xE1A0F00E).code == OpCode::Return);            // mov pc, lr
    CHECK(last(0xE8BD8010).code == OpCode::Return);            // pop {r4, pc}
    CHECK(last(0xE49DF004).code == OpCode::Return);            // pop {pc}
    CHECK(last(0xE12FFF33).code == OpCode::CallInd);           // blx r3
    CHECK(last(0xE12FFF13).code == OpCode::BranchInd);         // bx r3
    CHECK(last(0x979FF100).code == OpCode::BranchInd);         // ldrls pc, [pc, r0, lsl #2]
    CHECK(last(0xE8DFF000, true).code == OpCode::BranchInd);   // tbb [pc, r0]
    CHECK(last(0xEF000011).code == OpCode::CallInd);           // svc 0x11
    CHECK(last(0xE25EF004).code == OpCode::Return);            // subs pc, lr, #4
    CHECK(last(0xF8BD0A00).code == OpCode::Return);            // rfe sp!
    const auto in_thumb = lift(0x1000, decoded(0xF8D0F000, true));  // ldr pc, [r0], of an odd address
    const auto even = in_thumb->ops()[in_thumb->ops().size() - 2];
    CHECK(even.code == OpCode::IntAnd && even.in[1].offset == ~1u && last(0xF8D0F000, true).in[0] == even.out);
    const auto blx = last(0xFA00003E);  // to Thumb
    CHECK(blx.code == OpCode::Call && blx.in[0].offset == 0x1100);
    const auto to_literal = last(0xE51FF004, false, {.literal = 0x2001});  // ldr pc, [pc, #-4]
    CHECK(to_literal.code == OpCode::Branch && to_literal.in[0].offset == 0x2000);
}

TEST(a_literal_is_the_number_it_is) {
    const auto known = last(0xE59F0004, false, {.literal = 0x12345678});  // ldr r0, [pc, #4]
    CHECK(known.code == OpCode::Copy && known.in[0] == sim::pcode::constant(0x12345678, 4));
    const auto block = lift(0x1000, decode_arm(0xE59F0004));
    CHECK(block->ops().front().in[0] == PcodeDomain::ram(0x100C, 4));
}

TEST(what_is_the_machines_is_told) {
    CHECK(tells(last(0xEE070FBA), UserOp::WriteCp15, 0x7A05));       // mcr p15, 0, r0, c7, c10, 5
    CHECK(last(0xEE070FBA).in[2].size == 4);
    const auto sctlr = lift(0x1000, decode_arm(0xEE312F10));         // mrc p15, 1, r2, c1, c0, 0
    CHECK(tells(sctlr->ops().front(), UserOp::ReadCp15, 0x1010));
    CHECK(sctlr->ops().back().out == pcode_register::gpr(2));
    CHECK(tells(last(0xF10C0080), UserOp::DisableInterrupts, 2));    // cpsid i
    CHECK(tells(last(0xF10800C0), UserOp::EnableInterrupts, 3));     // cpsie if
    CHECK(tells(last(0xF102001F), UserOp::ChangeMode, 0x1F));        // cps #31
    CHECK(tells(last(0xE320F003), UserOp::WaitForInterrupt));
    CHECK(tells(last(0xE320F002), UserOp::WaitForEvent));
    CHECK(tells(last(0xE320F004), UserOp::SendEvent));
    CHECK(tells(last(0xF57FF01F), UserOp::ClearExclusive));
    CHECK(tells(last(0xF1010200), UserOp::SetBigEndian, 1));
    CHECK(tells(last(0xE1200070), UserOp::Breakpoint, 0));
    CHECK(tells(last(0xF96D0513), UserOp::SaveReturnState, 0x13));   // srsdb sp!, #19
    CHECK(!lift(0x1000, decode_arm(0xE7F000F0)).has_value());        // udf #0
    CHECK(!lift(0x1000, decode_arm(0xEC510F10)).has_value());        // mrrc
    CHECK(!lift(0x1000, decode_arm(0xEE000710)).has_value());        // mcr p7, ...

    // msr cpsr_f, r0: the flags, and nothing else; mrc p15, 0, APSR_nzcv, c7, c10, 3
    const auto flags = lift(0x1000, decode_arm(0xE128F000));
    const auto tested = lift(0x1000, decode_arm(0xEE17FF7A));
    for (const uint32_t at : {pcode_register::kN, pcode_register::kZ, pcode_register::kC, pcode_register::kV}) {
        const auto sets = [at](const sim::pcode::Op& op) { return op.out == pcode_register::flag(at); };
        CHECK(std::ranges::count_if(flags->ops(), sets) == 1 && std::ranges::count_if(tested->ops(), sets) == 1);
    }
    CHECK(flags->ops().back().out == PcodeDomain::kSaturated);
    CHECK(tested->ops().back().out == PcodeDomain::kOverflow);
    CHECK(tells(last(0xE121F000), UserOp::WriteCpsr, flags->ops().front().out.offset));  // msr cpsr_c, r0
    CHECK_EQ(lift(0x1000, decode_arm(0xE121F000))->ops().size(), size_t{2});
    CHECK(tells(last(0xE169F000), UserOp::WriteSpsr, 0));            // msr spsr_fc, r0

    // ldmdb r1, {r13, r14}^: where they are, and which
    const auto user = lift(0x1000, decode_arm(0xE9516000));
    CHECK(user->ops()[1].in[1] == sim::pcode::constant(uint32_t(-8), 4));
    CHECK(tells(user->ops().back(), UserOp::LoadUserRegisters, user->ops()[1].out.offset));
    CHECK_EQ(user->ops().back().in[2].offset, 0x6000u);
    const auto below = lift(0x1000, decode_arm(0xE8512000));  // ldmda r1, {r13}^
    CHECK(tells(below->ops()[1], UserOp::LoadUserRegisters, below->ops()[0].out.offset));
    // ldm sp!, {r0, pc}^ is an exception's return
    const auto back = lift(0x1000, decode_arm(0xE8FD8001));
    CHECK(tells(back->ops().front(), UserOp::RestoreStatus) && back->ops().back().code == OpCode::Return);
}

TEST(a_return_state_is_loaded_from_where_it_is) {
    const auto steps = [](uint32_t word) {
        std::vector<uint32_t> by;
        const auto block = lift(0x1000, decode_arm(word));
        for (const auto& op : block->ops()) {
            if (op.code == OpCode::IntAdd) {
                by.push_back(op.in[1].offset);
            }
        }
        return by;
    };
    using Steps = std::vector<uint32_t>;
    CHECK(steps(0xF8BD0A00) == Steps{8});                             // rfeia sp!
    CHECK((steps(0xF9300A00) == Steps{uint32_t(-8), uint32_t(-8)}));  // rfedb r0!
    CHECK(steps(0xF8100A00) == Steps{uint32_t(-4)});                  // rfeda r0
}

TEST(a_store_that_is_refused_is_jumped_over_and_no_more) {
    const auto block = lift(0x1000, decode_arm(0xE1A10F92));  // strexd r0, r2, r3, [r1]
    const auto ops = block->ops();
    const auto jump = std::ranges::find(ops, OpCode::CBranch, &sim::pcode::Op::code);
    const auto after = jump + ptrdiff_t(jump->in[0].offset);
    CHECK(std::prev(after)->code == OpCode::Store);
    CHECK_EQ(std::count_if(jump, after, [](const auto& op) { return op.code == OpCode::Store; }), 2);
}
