// What the instructions do (semantics.h): the interpreter's numbers against the definitions in the Book E and SPE
// manuals, and the P-code of every operation against the interpreter. The engines share the semantics, so that they
// agree says nothing about them.
#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <utility>

#include "e200/decode.h"
#include "e200/interp.h"
#include "e200/lift.h"
#include "lifted.h"
#include "mctest/test.h"

using namespace sim::e200;

namespace {

// As clang's assembler has them, not ours.
enum Word : uint32_t {
    kAdd = 0x7C642A14,           // add 3,4,5
    kAddo = 0x7C642E15,          // addo. 3,4,5
    kAddc = 0x7C642814,          // addc 3,4,5
    kAdde = 0x7C642914,          // adde 3,4,5
    kAddeo = 0x7C642D14,         // addeo 3,4,5
    kAddme = 0x7C6401D4,         // addme 3,4
    kAddze = 0x7C640194,         // addze 3,4
    kSubf = 0x7C642850,          // subf 3,4,5
    kSubfo = 0x7C642C50,         // subfo 3,4,5
    kSubfc = 0x7C642810,         // subfc 3,4,5
    kSubfe = 0x7C642910,         // subfe 3,4,5
    kSubfeo = 0x7C642D10,        // subfeo 3,4,5
    kSubfme = 0x7C6401D0,        // subfme 3,4
    kSubfze = 0x7C640190,        // subfze 3,4
    kNeg = 0x7C6400D1,           // neg. 3,4
    kNego = 0x7C6404D0,          // nego 3,4
    kLi = 0x3860FFFB,            // addi 3,0,-5
    kAddi = 0x3864FFFB,          // addi 3,4,-5
    kLis = 0x3C60FFFE,           // addis 3,0,-2
    kAddis = 0x3C64FFFF,         // addis 3,4,-1
    kAddic = 0x3064FFFF,         // addic 3,4,-1
    kAddicRc = 0x34640001,       // addic. 3,4,1
    kSubfic = 0x20640005,        // subfic 3,4,5
    kMulli = 0x1C64FFFD,         // mulli 3,4,-3
    kMullw = 0x7C6429D6,         // mullw 3,4,5
    kMullwo = 0x7C642DD6,        // mullwo 3,4,5
    kMulhw = 0x7C642897,         // mulhw. 3,4,5
    kMulhwu = 0x7C642816,        // mulhwu 3,4,5
    kDivw = 0x7C642BD6,          // divw 3,4,5
    kDivwo = 0x7C642FD6,         // divwo 3,4,5
    kDivwu = 0x7C642B96,         // divwu 3,4,5
    kDivwuo = 0x7C642F96,        // divwuo 3,4,5
    kAnd = 0x7C832838,           // and 3,4,5
    kAndc = 0x7C832878,          // andc 3,4,5
    kOr = 0x7C832B78,            // or 3,4,5
    kOrc = 0x7C832B38,           // orc 3,4,5
    kXor = 0x7C832A79,           // xor. 3,4,5
    kNand = 0x7C832BB8,          // nand 3,4,5
    kNor = 0x7C8328F8,           // nor 3,4,5
    kEqv = 0x7C832A38,           // eqv 3,4,5
    kAndi = 0x7083F000,          // andi. 3,4,0xF000
    kAndis = 0x74838000,         // andis. 3,4,0x8000
    kOri = 0x6083FFFF,           // ori 3,4,0xFFFF
    kOris = 0x64838001,          // oris 3,4,0x8001
    kXori = 0x6883FFFF,          // xori 3,4,0xFFFF
    kXoris = 0x6C838000,         // xoris 3,4,0x8000
    kExtsb = 0x7C830775,         // extsb. 3,4
    kExtsh = 0x7C830734,         // extsh 3,4
    kCntlzw = 0x7C830035,        // cntlzw. 3,4
    kByteTop = 0x5483463E,       // rlwinm 3,4,8,24,31
    kAround = 0x54831782,        // rlwinm 3,4,2,30,1
    kSlwi = 0x54832036,          // rlwinm 3,4,4,0,27
    kSrwi = 0x5483E13F,          // rlwinm. 3,4,28,4,31
    kClear = 0x548307FE,         // rlwinm 3,4,0,31,31
    kRlwnm = 0x5C83283E,         // rlwnm 3,4,5,0,31
    kRlwimi = 0x5083442E,        // rlwimi 3,4,8,16,23
    kRlwimiAround = 0x5083060E,  // rlwimi 3,4,0,24,7
    kSlw = 0x7C832830,           // slw 3,4,5
    kSrw = 0x7C832C30,           // srw 3,4,5
    kSraw = 0x7C832E30,          // sraw 3,4,5
    kSrawi = 0x7C830E70,         // srawi 3,4,1
    kSrawi0 = 0x7C830670,        // srawi 3,4,0
    kSrawi31 = 0x7C83FE71,       // srawi. 3,4,31
    kCmpw = 0x7C042800,          // cmpw 0,4,5
    kCmplw = 0x7C042840,         // cmplw 0,4,5
    kCmpwi = 0x2F84FFFF,         // cmpwi 7,4,-1
    kCmplwi = 0x2884FFFF,        // cmplwi 1,4,0xFFFF
    kMcrf = 0x4F800000,          // mcrf 7,0
    kCrand = 0x4FE00A02,         // crand 31,0,1
    kCrandc = 0x4FE00902,        // crandc 31,0,1
    kCreqv = 0x4FE00A42,         // creqv 31,0,1
    kCrnand = 0x4FE009C2,        // crnand 31,0,1
    kCrnor = 0x4FE00842,         // crnor 31,0,1
    kCror = 0x4FE00B82,          // cror 31,0,1
    kCrorc = 0x4FE00B42,         // crorc 31,0,1
    kCrxor = 0x4FE00982,         // crxor 31,0,1
    kMfcr = 0x7C600026,          // mfcr 3
    kMtcrf = 0x7C881120,         // mtcrf 0x81,4
    kMcrxr = 0x7F800400,         // mcrxr 7
    kIsel = 0x7C64289E,          // isel 3,4,5,2
    kIsel0 = 0x7C60289E,         // isel 3,0,5,2
    kB = 0x48000010,             // b .+16
    kBack = 0x4BFFFFF8,          // b .-8
    kBa = 0x48000102,            // ba 0x100
    kBl = 0x48000011,            // bl .+16
    kBeq = 0x41820010,           // bc 12,2,.+16
    kBne = 0x40820010,           // bc 4,2,.+16
    kBdnz = 0x4200FFF0,          // bc 16,0,.-16
    kBdz = 0x4240FFF0,           // bc 18,0,.-16
    kBdnzt = 0x41020010,         // bc 8,2,.+16
    kBdnzf = 0x40020010,         // bc 0,2,.+16
    kBdzt = 0x41420010,          // bc 10,2,.+16
    kBdzf = 0x40420010,          // bc 2,2,.+16
    kBeql = 0x41820011,          // bcl 12,2,.+16
    kBlr = 0x4E800020,           // blr
    kBeqlr = 0x4D820020,         // bclr 12,2
    kBdnzlr = 0x4E000020,        // bclr 16,0
    kBlrl = 0x4E800021,          // bclrl 20,0
    kBctr = 0x4E800420,          // bctr
    kBctrl = 0x4E800421,         // bctrl
    kBnectr = 0x4C820420,        // bcctr 4,2
    kLbz = 0x88640001,           // lbz 3,1(4)
    kLbz0 = 0x88600002,          // lbz 3,2(0)
    kLbzu = 0x8C640001,          // lbzu 3,1(4)
    kLbzx = 0x7C6428AE,          // lbzx 3,4,5
    kLbzux = 0x7C6428EE,         // lbzux 3,4,5
    kLhz = 0xA064FFFE,           // lhz 3,-2(4)
    kLhzu = 0xA464FFFE,          // lhzu 3,-2(4)
    kLha = 0xA864FFFE,           // lha 3,-2(4)
    kLhau = 0xAC64FFFE,          // lhau 3,-2(4)
    kLhzx = 0x7C642A2E,          // lhzx 3,4,5
    kLhzux = 0x7C642A6E,         // lhzux 3,4,5
    kLhax = 0x7C642AAE,          // lhax 3,4,5
    kLhaux = 0x7C642AEE,         // lhaux 3,4,5
    kLwz = 0x80640004,           // lwz 3,4(4)
    kLwzu = 0x84640004,          // lwzu 3,4(4)
    kLwzx = 0x7C64282E,          // lwzx 3,4,5
    kLwzx0 = 0x7C60282E,         // lwzx 3,0,5
    kLwzux = 0x7C64286E,         // lwzux 3,4,5
    kLhbrx = 0x7C642E2C,         // lhbrx 3,4,5
    kLwbrx = 0x7C642C2C,         // lwbrx 3,4,5
    kLmw = 0xBBC40004,           // lmw 30,4(4)
    kLwarx = 0x7C642828,         // lwarx 3,4,5
    kStb = 0x98640001,           // stb 3,1(4)
    kStbu = 0x9C640001,          // stbu 3,1(4)
    kStbx = 0x7C6429AE,          // stbx 3,4,5
    kStbux = 0x7C6429EE,         // stbux 3,4,5
    kSth = 0xB0640002,           // sth 3,2(4)
    kSthu = 0xB4640002,          // sthu 3,2(4)
    kSthx = 0x7C642B2E,          // sthx 3,4,5
    kSthux = 0x7C642B6E,         // sthux 3,4,5
    kStw = 0x90640004,           // stw 3,4(4)
    kStwu = 0x94840004,          // stwu 4,4(4)
    kStwx = 0x7C64292E,          // stwx 3,4,5
    kStwux = 0x7C64296E,         // stwux 3,4,5
    kSthbrx = 0x7C642F2C,        // sthbrx 3,4,5
    kStwbrx = 0x7C642D2C,        // stwbrx 3,4,5
    kStmw = 0xBFC40004,          // stmw 30,4(4)
    kStwcx = 0x7C64292D,         // stwcx. 3,4,5
    kDcbz = 0x7C042FEC,          // dcbz 4,5
    kMfctr = 0x7C6902A6,         // mfctr 3
    kMtxer = 0x7C8103A6,         // mtxer 4
    kMflr = 0x7C6802A6,          // mflr 3
    kEfsabs = 0x106402C4,        // efsabs 3,4
    kEfsnabs = 0x106402C5,       // efsnabs 3,4
    kEfsneg = 0x106402C6,        // efsneg 3,4
    kEfsadd = 0x10642AC0,        // efsadd 3,4,5
    kEfssub = 0x10642AC1,        // efssub 3,4,5
    kEfsmul = 0x10642AC8,        // efsmul 3,4,5
    kEfsdiv = 0x10642AC9,        // efsdiv 3,4,5
    kEfscmpgt = 0x13042ACC,      // efscmpgt 6,4,5
    kEfscmplt = 0x13042ACD,      // efscmplt 6,4,5
    kEfscmpeq = 0x13042ACE,      // efscmpeq 6,4,5
    kEfststgt = 0x13042ADC,      // efststgt 6,4,5
    kEfststlt = 0x13042ADD,      // efststlt 6,4,5
    kEfststeq = 0x13042ADE,      // efststeq 6,4,5
    kEfscfsi = 0x10602AD1,       // efscfsi 3,5
    kEfscfui = 0x10602AD0,       // efscfui 3,5
    kEfsctsi = 0x10602AD5,       // efsctsi 3,5
    kEfsctsiz = 0x10602ADA,      // efsctsiz 3,5
    kEfsctuiz = 0x10602AD8,      // efsctuiz 3,5
    kTwlti = 0x0E040005,         // twi 16,4,5
    kTwgti = 0x0D040005,         // twi 8,4,5
    kTweqi = 0x0C840005,         // twi 4,4,5
    kTwllti = 0x0C440005,        // twi 2,4,5
    kTwlgti = 0x0C240005,        // twi 1,4,5
    kTwnei = 0x0F040005,         // twi 24,4,5
    kWrtee = 0x7C800106,         // wrtee 4
    kWrteei1 = 0x7C008146,       // wrteei 1
    kWrteei0 = 0x7C000146,       // wrteei 0
    kTrap = 0x7FE00008,          // tw 31,0,0
    kTw = 0x7CC42808,            // tw 6,4,5
};

constexpr uint32_t kCa = kXerCa, kOvSo = kXerOv | kXerSo, kSo = kXerSo;
constexpr uint32_t kLt = 0x80000000, kGt = 0x40000000, kEq = 0x20000000, kSum = 0x10000000;  // of CR0
constexpr uint32_t kMin = 0x80000000, kMax = 0x7FFFFFFF, kOnes = ~0u;

struct NoMemory {
    constexpr Fault load(uint32_t, unsigned, uint32_t*) const { throw "no memory"; }
    constexpr Fault store(uint32_t, unsigned, uint32_t) const { throw "no memory"; }
    void translation_changed() const {}
    Stop on_interrupt(Vector, uint32_t) const { return {}; }
};

// r4 and r5 are what the instructions above read, r3 what they write; r0 is not zero, for those that take it for that.
struct In {
    uint32_t a = 0;
    uint32_t b = 0;
    uint32_t xer = 0;
    uint32_t cr = 0;
    uint32_t r3 = 0xDDDDDDDD;
};
struct Out {
    uint32_t r3 = 0xDDDDDDDD;
    uint32_t xer = 0;
    uint32_t cr = 0;
    bool operator==(const Out&) const = default;
};
constexpr CpuState state(const In& in) {
    CpuState s;
    s.gpr[0] = 0x0BAD0BAD;
    s.gpr[3] = in.r3;
    s.gpr[4] = in.a;
    s.gpr[5] = in.b;
    s.xer = in.xer;
    s.cr = in.cr;
    return s;
}
constexpr Out run(Word word, const In& in) {
    CpuState s = state(in);
    NoMemory m;
    Interp d{m, s, 0x1000};
    if (!perform(d, decode(word)) || d.stopped() || d.next != 0x1004) {
        throw word;
    }
    return {s.gpr[3], s.xer, s.cr};
}

// ---------------------------------------------------------------------------------- arithmetic

static_assert(run(kAdd, {kMax, 1}) == Out{kMin});  // no flag without its "o"
static_assert(run(kAddo, {kMax, 1}) == Out{kMin, kOvSo, kLt | kSum});
static_assert(run(kAddo, {1, 1, kOvSo}) == Out{2, kSo, kGt | kSum});  // OV goes, SO stays
static_assert(run(kAddo, {kMin, kMin}) == Out{0, kOvSo, kEq | kSum});
static_assert(run(kAddc, {kOnes, 1}) == Out{0, kCa} && run(kAddc, {1, 1, kCa}) == Out{2});
static_assert(run(kAddc, {1, 0}) == Out{1});
static_assert(run(kAdde, {kOnes, 0, kCa}) == Out{0, kCa} && run(kAdde, {kOnes, kOnes, kCa}) == Out{kOnes, kCa});
static_assert(run(kAdde, {1, 2}) == Out{3} && run(kAddeo, {kMax, 0, kCa}) == Out{kMin, kOvSo});
static_assert(run(kAddme, {0}) == Out{kOnes} && run(kAddme, {0, 0, kCa}) == Out{0, kCa});
static_assert(run(kAddme, {1}) == Out{0, kCa});
static_assert(run(kAddze, {kOnes, 0, kCa}) == Out{0, kCa} && run(kAddze, {7}) == Out{7});
static_assert(run(kSubf, {1, 3}) == Out{2} && run(kSubf, {3, 1}) == Out{kOnes - 1});  // rB - rA
static_assert(run(kSubfo, {1, kMin}) == Out{kMax, kOvSo} && run(kSubfo, {1, 1, kOvSo}) == Out{0, kSo});
static_assert(run(kSubfc, {3, 1, kCa}) == Out{kOnes - 1} && run(kSubfc, {1, 1}) == Out{0, kCa});  // CA: no borrow
static_assert(run(kSubfc, {0, 0}) == Out{0, kCa});
static_assert(run(kSubfe, {1, 1}) == Out{kOnes} && run(kSubfe, {1, 1, kCa}) == Out{0, kCa});
static_assert(run(kSubfe, {kOnes, kOnes}) == Out{kOnes} && run(kSubfe, {0, 5}) == Out{4, kCa});
static_assert(run(kSubfeo, {0, kMin}) == Out{kMax, kOvSo | kCa});
static_assert(run(kSubfme, {0}) == Out{kOnes - 1, kCa} && run(kSubfme, {kOnes}) == Out{kOnes});
static_assert(run(kSubfme, {kOnes, 0, kCa}) == Out{0, kCa});
static_assert(run(kSubfze, {0, 0, kCa}) == Out{0, kCa} && run(kSubfze, {0}) == Out{kOnes});
static_assert(run(kSubfze, {5, 0, kCa}) == Out{0xFFFFFFFB});
static_assert(run(kNeg, {1}) == Out{kOnes, 0, kLt} && run(kNeg, {kOnes, 0, kSo}) == Out{1, kSo, kGt | kSum});
static_assert(run(kNego, {kMin}) == Out{kMin, kOvSo} && run(kNego, {0, 0, kOvSo}) == Out{0, kSo});

static_assert(run(kLi, {}) == Out{0xFFFFFFFB} && run(kLis, {}) == Out{0xFFFE0000});  // rA of 0 is no register
static_assert(run(kAddi, {3}) == Out{0xFFFFFFFE} && run(kAddis, {0x1234}) == Out{0xFFFF1234});
static_assert(run(kAddic, {1}) == Out{0, kCa} && run(kAddic, {0, 0, kCa}) == Out{kOnes});
static_assert(run(kAddicRc, {kOnes}) == Out{0, kCa, kEq} && run(kAddicRc, {kMax}) == Out{kMin, 0, kLt});
static_assert(run(kSubfic, {3}) == Out{2, kCa} && run(kSubfic, {5}) == Out{0, kCa} && 
              run(kSubfic, {6, 0, kCa}) == Out{kOnes});

static_assert(run(kMulli, {5}) == Out{uint32_t(-15)} && run(kMullw, {0x10000, 0x10000}) == Out{0});
static_assert(run(kMullwo, {0x10000, 0x10000}) == Out{0, kOvSo} && run(kMullwo, {kOnes, kOnes, kOvSo}) == Out{1, kSo});
static_assert(run(kMullwo, {kMin, kOnes}) == Out{kMin, kOvSo} && run(kMullwo, {kMin, 1}) == Out{kMin});
static_assert(run(kMulhw, {kOnes, kOnes}) == Out{0, 0, kEq} && run(kMulhw, {kMin, 2}) == Out{kOnes, 0, kLt});
static_assert(run(kMulhwu, {kOnes, kOnes}) == Out{kOnes - 1} && run(kMulhwu, {kMin, 2}) == Out{1});
static_assert(run(kDivw, {uint32_t(-7), 2}) == Out{uint32_t(-3)} && run(kDivwu, {uint32_t(-7), 2}) == Out{0x7FFFFFFC});
static_assert(run(kDivw, {7, uint32_t(-2)}) == Out{uint32_t(-3)});
// (what is in rD then, the manual does not say)
static_assert(run(kDivwo, {7, 0}).xer == kOvSo && run(kDivwo, {kMin, kOnes}).xer == kOvSo);
static_assert(run(kDivwuo, {7, 0}).xer == kOvSo && run(kDivwuo, {kMin, kOnes, kOvSo}) == Out{0, kSo});

// ---------------------------------------------------------------------------------- logic, rotates and shifts

constexpr In kBits{0xFFFF0000, 0xFF00FF00};  // all four pairs of bits
static_assert(run(kAnd, kBits) == Out{0xFF000000} && run(kAndc, kBits) == Out{0x00FF0000});
static_assert(run(kOr, kBits) == Out{0xFFFFFF00} && run(kOrc, kBits) == Out{0xFFFF00FF});
static_assert(run(kXor, kBits) == Out{0x00FFFF00, 0, kGt} && run(kEqv, kBits) == Out{0xFF0000FF});
static_assert(run(kNand, kBits) == Out{0x00FFFFFF} && run(kNor, kBits) == Out{0x000000FF});
static_assert(run(kAndi, {kOnes}) == Out{0xF000, 0, kGt} && run(kAndis, {kOnes}) == Out{kMin, 0, kLt});
static_assert(run(kAndi, {0x0FFF, 0, kSo}) == Out{0, kSo, kEq | kSum});
static_assert(run(kOri, {0x80000001}) == Out{0x8000FFFF} && run(kOris, {0x10001}) == Out{0x80010001});  // no sign
static_assert(run(kXori, {0xF0F0}) == Out{0x0F0F} && run(kXoris, {0x80000001}) == Out{1});
static_assert(run(kExtsb, {0x12345680}) == Out{0xFFFFFF80, 0, kLt} && run(kExtsb, {0xFFFFFF7F}) == Out{0x7F, 0, kGt});
static_assert(run(kExtsh, {0x12348000}) == Out{0xFFFF8000} && run(kExtsh, {0x12347FFF}) == Out{0x7FFF});
static_assert(run(kCntlzw, {0}) == Out{32, 0, kGt} && run(kCntlzw, {kMin}) == Out{0, 0, kEq});
static_assert(run(kCntlzw, {1}).r3 == 31);

static_assert(run(kByteTop, {0x12345678}) == Out{0x12} && run(kAround, {kOnes}) == Out{0xC0000003});
static_assert(run(kAround, {0xC0000000}) == Out{3} && run(kClear, {0xFFFFFFFE}) == Out{0});
static_assert(run(kSlwi, {0x12345678}) == Out{0x23456780} && run(kSrwi, {0x12345678}) == Out{0x01234567, 0, kGt});
static_assert(run(kRlwnm, {0x80000001, 0x21}) == Out{3});  // by its low five bits
static_assert(run(kRlwimi, {0xEE, 0, 0, 0, 0xAABBCCDD}) == Out{0xAABBEEDD});
static_assert(run(kRlwimiAround, {0x11223344, 0, 0, 0, 0xAABBCCDD}) == Out{0x11BBCC44});
static_assert(run(kSlw, {1, 31}) == Out{kMin} && run(kSlw, {1, 32}) == Out{0} && run(kSlw, {1, 64}) == Out{1});
static_assert(run(kSrw, {kMin, 31}) == Out{1} && run(kSrw, {kMin, 32}) == Out{0} && 
              run(kSrw, {kMin, 64}) == Out{kMin});
// CA: a negative number lost ones
static_assert(run(kSraw, {kMin, 31, kCa}) == Out{kOnes} && run(kSraw, {0x80000001, 1}) == Out{0xC0000000, kCa});
static_assert(run(kSraw, {kMin, 32}) == Out{kOnes, kCa} && run(kSraw, {kMax, 32, kCa}) == Out{0});
static_assert(run(kSraw, {kOnes, 63}) == Out{kOnes, kCa} && run(kSraw, {kOnes, 64, kCa}) == Out{kOnes});
static_assert(run(kSrawi, {0xFFFFFFFD}) == Out{0xFFFFFFFE, kCa} && run(kSrawi, {5, 0, kCa}) == Out{2});
static_assert(run(kSrawi0, {kOnes, 0, kCa}) == Out{kOnes} && run(kSrawi31, {kMin + 1}) == Out{kOnes, kCa, kLt});

// ---------------------------------------------------------------------------------- CR

constexpr uint32_t cr_after(Word word, const In& in) {
    const Out o = run(word, in);
    if (o.r3 != in.r3 || o.xer != in.xer) {
        throw word;
    }
    return o.cr;
}
static_assert(cr_after(kCmpw, {kOnes, 1}) == kLt && cr_after(kCmplw, {kOnes, 1}) == kGt);
static_assert(cr_after(kCmpw, {5, 5, kSo, 0xFFFFFFFF}) == 0x3FFFFFFF);
static_assert(cr_after(kCmpwi, {kOnes}) == 2 && cr_after(kCmpwi, {0, 0, kOvSo}) == 5);        // to CR7
static_assert(cr_after(kCmplwi, {kOnes}) == 0x04000000 && cr_after(kCmplwi, {0xFFFF}) == 0x02000000);  // to CR1
static_assert(cr_after(kMcrf, {0, 0, 0, 0xA0000005}) == 0xA000000A);
static_assert(run(kMfcr, {0, 0, 0, 0x12345678}) == Out{0x12345678, 0, 0x12345678});
static_assert(cr_after(kMtcrf, {0x12345678, 0, 0, kOnes}) == 0x1FFFFFF8);
static_assert(run(kMcrxr, {0, 0, 0xE000007F}) == Out{0xDDDDDDDD, 0x7F, 0xE});

// The bit of each operation for 00, 01, 10 and 11, the last of these the lowest. It goes to bit 31, which was set.
constexpr unsigned truth(Word word) {
    unsigned r = 0;
    for (uint32_t v = 0; v < 4; ++v) {
        const uint32_t cr = (v << 30) | 1;
        const uint32_t after = cr_after(word, {0, 0, 0, cr});
        if (((after ^ cr) & ~1u) != 0) {
            throw word;
        }
        r = 2 * r + (after & 1);
    }
    return r;
}
static_assert(truth(kCrand) == 0b0001 && truth(kCrandc) == 0b0010 && truth(kCreqv) == 0b1001);
static_assert(truth(kCrnand) == 0b1110 && truth(kCrnor) == 0b1000 && truth(kCror) == 0b0111);
static_assert(truth(kCrorc) == 0b1011 && truth(kCrxor) == 0b0110);

static_assert(run(kIsel, {1, 2, 0, kEq}).r3 == 1 && run(kIsel, {1, 2, 0, ~kEq}).r3 == 2);
static_assert(run(kIsel0, {1, 2, 0, kEq}).r3 == 0 && run(kIsel0, {1, 2}).r3 == 2);

// ---------------------------------------------------------------------------------- branches

struct Went {
    uint32_t to = 0;
    uint32_t ctr = 0;
    uint32_t lr = 0;
    bool operator==(const Went&) const = default;
};
constexpr Went go(Word word, uint32_t cr = 0, uint32_t ctr = 0x2003, uint32_t lr = 0x3003) {
    CpuState s;
    s.cr = cr;
    s.ctr = ctr;
    s.lr = lr;
    NoMemory m;
    Interp d{m, s, 0x1000};
    if (!perform(d, decode(word)) || d.stopped() || s.cr != cr) {
        throw word;
    }
    return {d.next, s.ctr, s.lr};
}
constexpr uint32_t kC = 0x2003, kL = 0x3003;
static_assert(go(kB) == Went{0x1010, kC, kL} && go(kBack) == Went{0x0FF8, kC, kL} && go(kBa) == Went{0x100, kC, kL});
static_assert(go(kBl) == Went{0x1010, kC, 0x1004});
static_assert(go(kBeq, kEq) == Went{0x1010, kC, kL} && go(kBeq, ~kEq) == Went{0x1004, kC, kL});
static_assert(go(kBne, kEq) == Went{0x1004, kC, kL} && go(kBne, ~kEq) == Went{0x1010, kC, kL});
static_assert(go(kBeql, ~kEq) == Went{0x1004, kC, 0x1004});  // LR is written, taken or not
static_assert(go(kBdnz, 0, 1) == Went{0x1004, 0, kL} && go(kBdnz, 0, 2) == Went{0x0FF0, 1, kL});
static_assert(go(kBdnz, 0, 0) == Went{0x0FF0, kOnes, kL});  // counts first, and around
static_assert(go(kBdz, 0, 1) == Went{0x0FF0, 0, kL} && go(kBdz, 0, 2) == Went{0x1004, 1, kL});
constexpr bool takes(Word word, bool count_left, bool set) {
    const Went w = go(word, set ? kEq : 0, count_left ? 9 : 1);
    if (w.ctr != (count_left ? 8 : 0)) {  // counted, whatever the bit of CR
        throw word;
    }
    return w.to == 0x1010;
}
static_assert(takes(kBdnzt, true, true) && !takes(kBdnzt, true, false) && !takes(kBdnzt, false, true));
static_assert(takes(kBdnzf, true, false) && !takes(kBdnzf, true, true) && !takes(kBdnzf, false, false));
static_assert(takes(kBdzt, false, true) && !takes(kBdzt, false, false) && !takes(kBdzt, true, true));
static_assert(takes(kBdzf, false, false) && !takes(kBdzf, false, true) && !takes(kBdzf, true, false));
static_assert(go(kBlr) == Went{0x3000, kC, kL} && go(kBlrl) == Went{0x3000, kC, 0x1004});  // to the LR there was
static_assert(go(kBeqlr, kEq).to == 0x3000 && go(kBeqlr).to == 0x1004 && go(kBdnzlr, 0, 1) == Went{0x1004, 0, kL});
static_assert(go(kBctr) == Went{0x2000, kC, kL} && go(kBctrl) == Went{0x2000, kC, 0x1004});
static_assert(go(kBnectr).to == 0x2000 && go(kBnectr, kEq).to == 0x1004);

// ---------------------------------------------------------------------------------- memory

// 64 bytes at 0, of which byte n was 0x80 + n; or addresses with nothing behind them.
struct Bytes {
    std::array<uint8_t, 64> at{};
    unsigned loads = 0;
    constexpr Bytes() {
        for (size_t n = 0; n < at.size(); ++n) {
            at[n] = uint8_t(0x80 + n);
        }
    }
    constexpr Fault load(uint32_t ea, unsigned size, uint32_t* v) {
        ++loads;
        if (ea > at.size() - size) {
            throw ea;
        }
        *v = 0;
        for (unsigned k = 0; k < size; ++k) {
            *v = (*v << 8) | at[ea + k];
        }
        return Fault::None;
    }
    constexpr Fault store(uint32_t ea, unsigned size, uint32_t v) {
        if (ea > at.size() - size) {
            throw ea;
        }
        for (unsigned k = 0; k < size; ++k) {
            at[ea + k] = uint8_t(v >> (8 * (size - 1 - k)));
        }
        return Fault::None;
    }
    constexpr uint32_t word(uint32_t ea) {
        uint32_t v = 0;
        load(ea, 4, &v);
        return v;
    }
    void translation_changed() const {}
    Stop on_interrupt(Vector, uint32_t) const { return {}; }
};
struct Loaded {
    uint32_t v = 0;
    uint32_t r4 = 0;
    bool operator==(const Loaded&) const = default;
};
constexpr Loaded load(Word word, uint32_t a, uint32_t b = 0) {
    CpuState s = state({a, b});
    Bytes m;
    Interp d{m, s, 0x1000};
    if (!perform(d, decode(word)) || d.stopped() || m.loads != 1) {
        throw word;
    }
    return {s.gpr[3], s.gpr[4]};
}
static_assert(load(kLbz, 7) == Loaded{0x88, 7} && load(kLbzu, 7) == Loaded{0x88, 8});
static_assert(load(kLbz0, 7) == Loaded{0x82, 7});
static_assert(load(kLbzx, 7, 9) == Loaded{0x90, 7} && load(kLbzux, 7, 9) == Loaded{0x90, 16});
static_assert(load(kLhz, 6) == Loaded{0x8485, 6} && load(kLhzu, 6) == Loaded{0x8485, 4});
static_assert(load(kLha, 6) == Loaded{0xFFFF8485, 6} && load(kLhau, 6) == Loaded{0xFFFF8485, 4});
static_assert(load(kLhzx, 6, 2) == Loaded{0x8889, 6} && load(kLhzux, 6, 2) == Loaded{0x8889, 8});
static_assert(load(kLhax, 6, 2) == Loaded{0xFFFF8889, 6} && load(kLhaux, 6, 2) == Loaded{0xFFFF8889, 8});
static_assert(load(kLwz, 5) == Loaded{0x898A8B8C, 5} && load(kLwzu, 5) == Loaded{0x898A8B8C, 9});
static_assert(load(kLwzx, 5, 3) == Loaded{0x88898A8B, 5} && load(kLwzux, 5, 3) == Loaded{0x88898A8B, 8});
static_assert(load(kLwzx0, 5, 3) == Loaded{0x83848586, 5});  // rA of 0 is no register
static_assert(load(kLhbrx, 6, 2) == Loaded{0x8988, 6} && load(kLwbrx, 6, 2) == Loaded{0x8B8A8988, 6});

struct Stored {
    uint32_t word = 0;  // at 8
    uint32_t r4 = 0;
    bool operator==(const Stored&) const = default;
};
constexpr Stored store(Word word, uint32_t a, uint32_t b = 0) {
    CpuState s = state({a, b, 0, 0, 0x11223344});
    Bytes m;
    Interp d{m, s, 0x1000};
    if (!perform(d, decode(word)) || d.stopped() || s.gpr[3] != 0x11223344 || m.word(4) != 0x84858687 ||
        m.word(12) != 0x8C8D8E8F) {
        throw word;
    }
    return {m.word(8), s.gpr[4]};
}
static_assert(store(kStb, 8) == Stored{0x88448A8B, 8} && store(kStbu, 8) == Stored{0x88448A8B, 9});
static_assert(store(kStbx, 8, 2) == Stored{0x8889448B, 8} && store(kStbux, 8, 2) == Stored{0x8889448B, 10});
static_assert(store(kSth, 8) == Stored{0x88893344, 8} && store(kSthu, 8) == Stored{0x88893344, 10});
static_assert(store(kSthx, 8, 0) == Stored{0x33448A8B, 8} && store(kSthux, 4, 4) == Stored{0x33448A8B, 8});
static_assert(store(kStw, 4) == Stored{0x11223344, 4});
static_assert(store(kStwu, 4) == Stored{4, 8});  // (stwu r1,-n(r1): what is stored is rA before)
static_assert(store(kStwx, 4, 4) == Stored{0x11223344, 4} && store(kStwux, 4, 4) == Stored{0x11223344, 8});
static_assert(store(kSthbrx, 4, 4) == Stored{0x44338A8B, 4} && store(kStwbrx, 4, 4) == Stored{0x44332211, 4});

static_assert([] {
    CpuState s = state({4});
    Bytes m;
    Interp d{m, s, 0x1000};
    perform(d, decode(kLmw));
    const bool loaded = s.cycles == 1 && s.gpr[29] == 0 && s.gpr[30] == 0x88898A8B && s.gpr[31] == 0x8C8D8E8F;
    s.gpr[30] = 1;
    s.gpr[31] = 2;
    perform(d, decode(kStmw));
    return loaded && m.word(4) == 0x84858687 && m.word(8) == 1 && m.word(12) == 2 && m.word(16) == 0x90919293;
}());
static_assert([] {
    CpuState s = state({30, 7});  // 37, in the line at 32
    Bytes m;
    Interp d{m, s, 0x1000};
    perform(d, decode(kDcbz));
    return m.word(28) == 0x9C9D9E9F && m.word(32) == 0 && m.word(60) == 0;
}());
static_assert([] {
    CpuState s = state({4, 4, kSo, 0xFFFFFFFF});
    Bytes m;
    Interp d{m, s, 0x1000};
    perform(d, decode(kStwcx));
    const bool refused = m.word(8) == 0x88898A8B && s.cr == 0x1FFFFFFF;
    perform(d, decode(kLwarx));
    const bool loaded = s.gpr[3] == 0x88898A8B;
    s.gpr[5] = 8;
    perform(d, decode(kStwcx));
    const bool elsewhere = m.word(12) == 0x8C8D8E8F && s.cr == 0x1FFFFFFF;
    s.gpr[5] = 4;
    perform(d, decode(kLwarx));
    s.gpr[3] = 5;
    perform(d, decode(kStwcx));
    const bool stored = m.word(8) == 5 && s.cr == 0x3FFFFFFF;
    s.gpr[3] = 6;
    perform(d, decode(kStwcx));  // (the reservation went with the first)
    return refused && loaded && elsewhere && stored && m.word(8) == 5 && s.cr == 0x1FFFFFFF;
}());

// ---------------------------------------------------------------------------------- what is not constexpr

// For a = -1, 1, 5 and 6, against 5, a digit each: 1 if it traps
unsigned traps(Word word) {
    unsigned r = 0;
    for (const uint32_t a : {kOnes, 1u, 5u, 6u}) {
        CpuState s = state({a, 5});
        NoMemory m;
        Interp d{m, s, 0x1000};
        const bool done = perform(d, decode(word));
        r = 10 * r + (done && d.stopped() && s.esr == kEsrPtr && s.srr0 == 0x1000 ? 1 : 0);
    }
    return r;
}

struct Float {
    uint32_t v = 0;
    uint32_t cr = 0;
    uint32_t flags = 0;
};
Float on_spe(Word word, uint32_t a, uint32_t b) {
    CpuState s = state({a, b});
    NoMemory m;
    Interp d{m, s, 0x1000};
    perform(d, decode(word));
    return {s.gpr[3], s.cr, s.spefscr};
}
uint32_t f(float v) {
    return std::bit_cast<uint32_t>(v);
}

}  // namespace

TEST(a_trap_is_for_the_relations_it_names) {
    CHECK_EQ(traps(kTwlti), 1100u);
    CHECK_EQ(traps(kTwgti), 1u);
    CHECK_EQ(traps(kTweqi), 10u);
    CHECK_EQ(traps(kTwllti), 100u);
    CHECK_EQ(traps(kTwlgti), 1001u);
    CHECK_EQ(traps(kTwnei), 1101u);
    CHECK_EQ(traps(kTw), 110u);
    CHECK_EQ(traps(kTrap), 1111u);
}

TEST(special_registers_move_to_and_from_the_general_ones) {
    CpuState s = state({0xFFFFFFFF});
    s.lr = 0x1111;
    s.ctr = 0x2222;
    NoMemory m;
    Interp d{m, s, 0x1000};
    perform(d, decode(kMflr));
    CHECK_EQ(s.gpr[3], 0x1111u);
    perform(d, decode(kMfctr));
    CHECK_EQ(s.gpr[3], 0x2222u);
    perform(d, decode(kMtxer));
    CHECK_EQ(s.xer, 0xE000007Fu);
}

TEST(only_the_external_enable_is_written) {
    CpuState s = state({~kMsrPr});
    s.msr = kMsrMe;
    NoMemory m;
    Interp d{m, s, 0x1000};
    constexpr uint32_t kBoth = kMsrMe | kMsrEe;
    for (const auto& [word, msr] : {std::pair{kWrtee, kBoth}, {kWrteei0, kMsrMe}, {kWrteei1, kBoth}}) {
        perform(d, decode(word));
        CHECK_EQ(s.msr, msr);
    }
    s.gpr[4] = 0;
    perform(d, decode(kWrtee));
    CHECK_EQ(s.msr, kMsrMe);
}

TEST(single_precision) {
    CHECK_EQ(on_spe(kEfsadd, f(1.5F), f(2.25F)).v, f(3.75F));
    CHECK_EQ(on_spe(kEfssub, f(1.5F), f(2.25F)).v, f(-0.75F));  // a - b
    CHECK_EQ(on_spe(kEfsmul, f(1.5F), f(-2.0F)).v, f(-3.0F));
    CHECK_EQ(on_spe(kEfsdiv, f(3.0F), f(2.0F)).v, f(1.5F));  // a / b
    CHECK_EQ(on_spe(kEfsabs, f(-3.0F), 0).v, f(3.0F));
    CHECK_EQ(on_spe(kEfsnabs, f(3.0F), 0).v, f(-3.0F));
    CHECK_EQ(on_spe(kEfsneg, f(3.0F), 0).v, f(-3.0F));
    CHECK_EQ(on_spe(kEfsdiv, f(3.0F), 0).flags & (kSpefscrFdbz | kSpefscrFinv), kSpefscrFdbz);

    CHECK_EQ(on_spe(kEfscfsi, 0, uint32_t(-7)).v, f(-7.0F));
    CHECK_EQ(on_spe(kEfscfui, 0, kMin).v, f(2147483648.0F));
    CHECK_EQ(on_spe(kEfsctsi, 0, f(-2.75F)).v, uint32_t(-3));   // to the nearest
    CHECK_EQ(on_spe(kEfsctsiz, 0, f(-2.75F)).v, uint32_t(-2));  // to zero
    CHECK_EQ(on_spe(kEfsctuiz, 0, f(3e9F)).v, 3000000000u);
}

// The answer is the field's second bit, where a branch asks for "greater".
TEST(comparisons_of_floating_numbers) {
    constexpr uint32_t kYes = 0x40;  // in CR6
    for (const auto& [gt, lt, eq] : {std::array{kEfscmpgt, kEfscmplt, kEfscmpeq}, {kEfststgt, kEfststlt, kEfststeq}}) {
        CHECK_EQ(on_spe(gt, f(2.0F), f(1.0F)).cr, kYes);
        CHECK_EQ(on_spe(gt, f(1.0F), f(2.0F)).cr, 0u);
        CHECK_EQ(on_spe(gt, f(1.0F), f(1.0F)).cr, 0u);
        CHECK_EQ(on_spe(lt, f(-2.0F), f(1.0F)).cr, kYes);
        CHECK_EQ(on_spe(lt, f(1.0F), f(1.0F)).cr, 0u);
        CHECK_EQ(on_spe(eq, f(0.0F), f(-0.0F)).cr, kYes);
        CHECK_EQ(on_spe(eq, f(1.0F), f(2.0F)).cr, 0u);
    }
}

TEST(every_operation_lifts_to_what_the_interpreter_does) {
    std::mt19937 random(20261227);
    const auto pair = std::make_unique<sim::e200::test::Pair>(random);
    size_t failed = 0;
    std::set<Op> seen;
    for (const uint32_t opcode : {3u, 4u, 7u, 8u, 10u, 11u, 12u, 13u, 14u, 15u, 16u, 18u, 19u, 20u, 21u, 23u, 24u, 25u,
                                  26u, 27u, 28u, 29u, 31u, 32u, 33u, 34u, 35u, 36u, 37u, 38u, 39u, 40u, 41u, 42u, 43u,
                                  44u, 45u, 46u, 47u}) {
        // where there is an extended opcode, each of them in turn
        const bool extended = opcode == 4 || opcode == 19 || opcode == 31;
        for (uint32_t round = 0; round < (extended ? 2048u * 60 : 6000u); ++round) {
            const uint32_t low = extended ? round % 2048 : uint32_t(random()) & 0x7FF;
            uint32_t word = (opcode << 26) | (uint32_t(random()) & 0x03FFF800) | low;
            Insn in = decode(word);
            if (!has_shared_semantics(in.op)) {
                continue;
            }
            if (in.op == Op::Mfspr || in.op == Op::Mtspr) {
                constexpr std::array kSome{spr::kXer, spr::kLr, spr::kCtr, spr::kSprg0, spr::kUsprg0};
                in.spr = kSome[random() % kSome.size()];
            }
            pair->shuffle(random);
            seen.insert(in.op);
            const auto pc = uint32_t(random()) & ~3u;
            const char* const what = pair->difference(pc, in);
            if (what[0] != '\0' && failed++ < 10) {
                mctest::check(false, disassemble(in, pc) + ": " + what);
            }
        }
    }
    CHECK_EQ(failed, size_t{0});
    size_t shared = 0;
    for (unsigned op = 0; op < unsigned(Op::Count_); ++op) {
        shared += has_shared_semantics(Op(op)) ? 1u : 0u;
        if (has_shared_semantics(Op(op)) && !seen.contains(Op(op))) {
            Insn in;
            in.op = Op(op);
            mctest::check(false, std::string(mnemonic(in)) + " was not tried");
        }
    }
    CHECK_EQ(seen.size(), shared);
}

TEST(a_division_without_a_quotient_overflows_when_lifted) {
    std::mt19937 random(1);
    const auto pair = std::make_unique<sim::e200::test::Pair>(random);
    for (const uint32_t word : {0x7C642FD6u, 0x7C642F96u}) {  // divwo r3, r4, r5; divwuo
        for (const auto& [a, b] : {std::pair{7u, 0u}, {kMin, ~0u}, {kMin, 1u}, {7u, ~0u}, {7u, 2u}}) {
            pair->s = {};
            pair->s.gpr[4] = a;
            pair->s.gpr[5] = b;
            CHECK_EQ(std::string(pair->difference(0x1000, decode(word))), "");
        }
    }
}

TEST(what_is_the_machines_lifts_to_what_the_decompiler_shows) {
    using sim::pcode::OpCode;
    const auto last = [](uint32_t word) { return lift(0x1000, decode(word))->ops().back().code; };
    CHECK(last(0x4C000064) == OpCode::Return);     // rfi
    CHECK(last(0x44000002) == OpCode::CallInd);    // sc
    CHECK(last(0x7C000124) == OpCode::CallOther);  // mtmsr r0
    CHECK(last(0x7C0007A4) == OpCode::CallOther);  // tlbwe
    CHECK(lift(0x1000, decode(0x429F0005))->ops().size() == 1);  // bcl 20,31,.+4 is no call: it has LR
    CHECK(!lift(0x1000, decode(0xFC000000)).has_value());
}
