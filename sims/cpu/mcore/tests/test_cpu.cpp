// Every operation of the interpreter, at the edges of its values, against what the M·CORE manual says of it. "Measured"
// is what an SC560002 does where the manual is silent or says something else. Exceptions, privilege and alignment as
// the machine has them are test_machine.cpp's.
#include <string>
#include <tuple>

#include "cpu_cases.h"

using namespace sim::mcore;
using namespace sim::mcore::encode;
using namespace sim::mcore::test;

namespace {

constexpr uint32_t kIntMin = 0x80000000u;
constexpr uint32_t kIntMax = 0x7FFFFFFFu;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

Stop on_interpreter(CpuState& s, Env& env, uint32_t pc, uint64_t limit) { return interpret<false>(s, env, pc, limit); }

void check_case(const Case& c) {
    const std::string wrong = difference(c, on_interpreter);
    if (!wrong.empty()) {
        std::fprintf(stderr, "  %s: %s\n", c.name.c_str(), wrong.c_str());
        mctest::failures()++;
    }
}
void check_all(const std::vector<Case>& cases) {
    for (const Case& c : cases) {
        check_case(c);
    }
}

// An instruction whose rx (and for a compare only C) changes; C after it is as before where no value is given.
Case op1(const char* name, uint16_t word, uint32_t x, uint32_t c, uint32_t want, int want_c = -1) {
    return T(name, {word}).r(word & 15, x).c(c).xr(word & 15, want).xc(want_c);
}
Case op2(const char* name, uint16_t word, uint32_t x, uint32_t y, uint32_t c, uint32_t want, int want_c = -1) {
    return op1(name, word, x, c, want, want_c).r((word >> 4) & 15, y);
}
Case cmp1(const char* name, uint16_t word, uint32_t x, uint32_t c, int want_c) {
    return T(name, {word}).r(word & 15, x).c(c).xc(want_c);
}
Case cmp2(const char* name, uint16_t word, uint32_t x, uint32_t y, uint32_t c, int want_c) {
    return cmp1(name, word, x, c, want_c).r((word >> 4) & 15, y);
}

}  // namespace

// Each encoder gives the word the disassembler reads as the instruction meant.
TEST(mcore_encoders) {
    const uint32_t pc = kCode;
    struct Encoding {
        uint16_t word;
        const char* text;
    } encodings[] = {
        {bkpt(), "bkpt"},
        {sync(), "sync"},
        {rte(), "rte"},
        {rfi(), "rfi"},
        {stop(), "stop"},
        {wait(), "wait"},
        {doze(), "doze"},
        {idly4(), "idly4"},
        {trap(0), "trap 0"},
        {trap(3), "trap 3"},
        {mvc(2), "mvc r2"},
        {mvcv(15), "mvcv r15"},
        {ldq(2), "ldq r4-r7, (r2)"},
        {stq(15), "stq r4-r7, (r15)"},
        {ldm(1), "ldm r1-r15, (r0)"},
        {stm(14), "stm r14-r15, (r0)"},
        {dect(3), "dect r3"},
        {decf(3), "decf r3"},
        {inct(3), "inct r3"},
        {incf(3), "incf r3"},
        {jmp(15), "jmp r15"},
        {jsr(14), "jsr r14"},
        {ff1(2), "ff1 r2"},
        {brev(2), "brev r2"},
        {xtrb(0, 2), "xtrb0 r1, r2"},
        {xtrb(3, 1), "xtrb3 r1, r1"},
        {zextb(2), "zextb r2"},
        {sextb(2), "sextb r2"},
        {zexth(2), "zexth r2"},
        {sexth(2), "sexth r2"},
        {declt(2), "declt r2"},
        {tstnbz(2), "tstnbz r2"},
        {decgt(2), "decgt r2"},
        {decne(2), "decne r2"},
        {clrt(2), "clrt r2"},
        {clrf(2), "clrf r2"},
        {abs_(2), "abs r2"},
        {not_(2), "not r2"},
        {movt(2, 3), "movt r2, r3"},
        {mult(2, 3), "mult r2, r3"},
        {subu(2, 3), "subu r2, r3"},
        {addc(2, 3), "addc r2, r3"},
        {subc(2, 3), "subc r2, r3"},
        {movf(2, 3), "movf r2, r3"},
        {lsr(2, 3), "lsr r2, r3"},
        {cmphs(2, 3), "cmphs r2, r3"},
        {cmplt(2, 3), "cmplt r2, r3"},
        {tst(2, 3), "tst r2, r3"},
        {cmpne(2, 3), "cmpne r2, r3"},
        {mov(2, 3), "mov r2, r3"},
        {bgenr(2, 3), "bgenr r2, r3"},
        {rsub(2, 3), "rsub r2, r3"},
        {ixw(2, 3), "ixw r2, r3"},
        {and_(2, 3), "and r2, r3"},
        {xor_(2, 3), "xor r2, r3"},
        {asr(2, 3), "asr r2, r3"},
        {lsl(2, 3), "lsl r2, r3"},
        {addu(2, 3), "addu r2, r3"},
        {ixh(2, 3), "ixh r2, r3"},
        {or_(2, 3), "or r2, r3"},
        {andn(2, 3), "andn r2, r3"},
        {mulsh(2, 3), "mulsh r2, r3"},
        {mfcr(2, 0), "mfcr r2, psr"},
        {mfcr(2, 12), "mfcr r2, gsr"},
        {mtcr(2, 1), "mtcr r2, vbr"},
        {mtcr(2, 11), "mtcr r2, gcr"},
        {psrset(kAf), "psrset af"},
        {psrclr(kAf), "psrclr af"},
        {psrset(kIe | kFe | kEe), "psrset ie,fe,ee"},
        {psrclr(kFe), "psrclr fe"},
        {addi(2, 1), "addi r2, 1"},
        {addi(2, 32), "addi r2, 32"},
        {cmplti(2, 32), "cmplti r2, 32"},
        {subi(2, 32), "subi r2, 32"},
        {rsubi(2, 31), "rsubi r2, 31"},
        {cmpnei(2, 0), "cmpnei r2, 0"},
        {bmaski(2, 8), "bmaski r2, 8"},
        {bmaski(2, 32), "bmaski r2, 32"},
        {divu(2), "divu r2, r1"},
        {andi(2, 31), "andi r2, 31"},
        {bclri(2, 31), "bclri r2, 31"},
        {bgeni(2, 7), "bgeni r2, 7"},
        {divs(2), "divs r2, r1"},
        {bseti(2, 0), "bseti r2, 0"},
        {btsti(2, 31), "btsti r2, 31"},
        {rotli(2, 1), "rotli r2, 1"},
        {xsr(2), "xsr r2"},
        {asri(2, 31), "asri r2, 31"},
        {asrc(2), "asrc r2"},
        {lsli(2, 1), "lsli r2, 1"},
        {lslc(2), "lslc r2"},
        {lsri(2, 31), "lsri r2, 31"},
        {lsrc(2), "lsrc r2"},
        {movi(2, 127), "movi r2, 127"},
        {ld(2, 3, 60), "ld r2, (r3, 60)"},
        {st(2, 3, 4), "st r2, (r3, 4)"},
        {ldb(2, 3, 15), "ldb r2, (r3, 15)"},
        {stb(2, 3, 0), "stb r2, (r3, 0)"},
        {ldh(2, 3, 30), "ldh r2, (r3, 30)"},
        {sth(2, 3, 2), "sth r2, (r3, 2)"},
        {bt(pc, pc + 2048), "bt 0x004800"},
        {bf(pc, pc + 2 - 2048), "bf 0x003802"},
        {br(pc, pc + 4), "br 0x004004"},
        {bsr(pc, pc), "bsr 0x004000"},
        {loopt(3, pc, pc - 30), "loopt r3, 0x003fe2"},
        {loopt(3, pc, pc), "loopt r3, 0x004000"},
        {lrw(2, pc, pc), "lrw r2, [0x004000]"},
        {lrw(14, pc, pc + 1020), "lrw r14, [0x0043fc]"},
        {jmpi(pc, pc + 8), "jmpi [0x004008]"},
        {jsri(pc, pc + 4), "jsri [0x004004]"},
    };

    for (const Encoding& e : encodings) {
        CHECK_EQ(disassemble(e.word, pc), std::string(e.text));
    }
}

// Modulo 2^32. Only the compares, the tests and the few that say so set C; the others leave it, so they are run with
// both.
TEST(mcore_add_sub) {
    std::vector<Case> cs = {
        op2("addu 0+0", addu(2, 3), 0, 0, 1, 0),
        op2("addu 1+ffffffff wraps", addu(2, 3), 1, kAllOnes, 0, 0),
        op2("addu 7fffffff+1", addu(2, 3), kIntMax, 1, 1, kIntMin),
        op2("addu 80000000+80000000", addu(2, 3), kIntMin, kIntMin, 0, 0),
        op2("addu -1+-1", addu(2, 3), kAllOnes, kAllOnes, 1, 0xFFFFFFFE),
        op1("addu r2, r2 doubles", addu(2, 2), 0x40000001, 0, 0x80000002),
        op2("subu 0-1", subu(2, 3), 0, 1, 0, kAllOnes),
        op2("subu 80000000-1", subu(2, 3), kIntMin, 1, 1, kIntMax),
        op2("subu 0-80000000", subu(2, 3), 0, kIntMin, 0, kIntMin),
        op2("subu 7fffffff-ffffffff", subu(2, 3), kIntMax, kAllOnes, 1, kIntMin),
        op1("subu r2, r2 is 0", subu(2, 2), 0x1234, 1, 0),
        op2("rsub: ry - rx", rsub(2, 3), 1, 0, 0, kAllOnes),
        op2("rsub 7fffffff-80000000", rsub(2, 3), kIntMin, kIntMax, 1, kAllOnes),
        op2("rsub 5-7", rsub(2, 3), 7, 5, 0, 0xFFFFFFFE),
        op1("rsub r2, r2 is 0", rsub(2, 2), 0x1234, 1, 0),
        op1("addi 1", addi(2, 1), kAllOnes, 0, 0),
        op1("addi 32", addi(2, 32), 0, 1, 32),
        op1("addi 7fffffff+1", addi(2, 1), kIntMax, 0, kIntMin),
        op1("addi 32 to ffffffe0", addi(2, 32), 0xFFFFFFE0, 1, 0),
        op1("subi 1 from 0", subi(2, 1), 0, 0, kAllOnes),
        op1("subi 32", subi(2, 32), 32, 1, 0),
        op1("subi 32 from 80000000", subi(2, 32), kIntMin, 0, 0x7FFFFFE0),
        op1("rsubi 0: negate", rsubi(2, 0), 1, 0, kAllOnes),
        op1("rsubi 0 of 80000000", rsubi(2, 0), kIntMin, 1, kIntMin),
        op1("rsubi 31 - 0", rsubi(2, 31), 0, 0, 31),
        op1("rsubi 31 - ffffffff", rsubi(2, 31), kAllOnes, 1, 32),
        op1("rsubi 31 - 7fffffff", rsubi(2, 31), kIntMax, 0, 0x80000020),
        op2("ixh: rx + 2 ry", ixh(2, 3), 100, 3, 0, 106),
        op2("ixh ry 80000000 (the shift drops it)", ixh(2, 3), 100, kIntMin, 1, 100),
        op2("ixh ry -1", ixh(2, 3), 100, kAllOnes, 0, 98),
        op2("ixw: rx + 4 ry", ixw(2, 3), 100, 3, 1, 112),
        op2("ixw ry 40000000 (the shift drops it)", ixw(2, 3), 100, 0x40000000, 0, 100),
        op2("ixw ry -1", ixw(2, 3), 100, kAllOnes, 1, 96),
        op1("ixw r2, r2: 5 x", ixw(2, 2), 3, 0, 15),
        // addc: rx + ry + C, C the carry out of bit 31; subc: rx - ry - !C, C set for no borrow.
        op2("addc 0+0+0", addc(2, 3), 0, 0, 0, 0, 0),
        op2("addc 0+0+1", addc(2, 3), 0, 0, 1, 1, 0),
        op2("addc ffffffff+0+1", addc(2, 3), kAllOnes, 0, 1, 0, 1),
        op2("addc ffffffff+ffffffff+1", addc(2, 3), kAllOnes, kAllOnes, 1, kAllOnes, 1),
        op2("addc ffffffff+ffffffff+0", addc(2, 3), kAllOnes, kAllOnes, 0, 0xFFFFFFFE, 1),
        op2("addc 7fffffff+1: signed overflow, no carry", addc(2, 3), kIntMax, 1, 0, kIntMin, 0),
        op2("addc 80000000+80000000", addc(2, 3), kIntMin, kIntMin, 0, 0, 1),
        op2("addc 1+ffffffff", addc(2, 3), 1, kAllOnes, 0, 0, 1),
        op2("addc 7fffffff+80000000+1", addc(2, 3), kIntMax, kIntMin, 1, 0, 1),
        op1("addc r2, r2 with C", addc(2, 2), kIntMin, 1, 1, 1),
        op2("subc 5-3, C set", subc(2, 3), 5, 3, 1, 2, 1),
        op2("subc 5-5, C set", subc(2, 3), 5, 5, 1, 0, 1),
        op2("subc 5-5, C clear: borrow", subc(2, 3), 5, 5, 0, kAllOnes, 0),
        op2("subc 0-0, C clear", subc(2, 3), 0, 0, 0, kAllOnes, 0),
        op2("subc 0-1, C set", subc(2, 3), 0, 1, 1, kAllOnes, 0),
        op2("subc ffffffff-ffffffff", subc(2, 3), kAllOnes, kAllOnes, 1, 0, 1),
        op2("subc 80000000-1", subc(2, 3), kIntMin, 1, 1, kIntMax, 1),
        op2("subc 0-ffffffff", subc(2, 3), 0, kAllOnes, 1, 1, 0),
        op2("subc ffffffff-0, C clear", subc(2, 3), kAllOnes, 0, 0, 0xFFFFFFFE, 1),
        op2("subc 6-5, C clear", subc(2, 3), 6, 5, 0, 0, 1),
        op1("subc r2, r2, C clear", subc(2, 2), 7, 0, kAllOnes, 0),
        op1("subc r2, r2, C set", subc(2, 2), 7, 1, 0, 1),
        // 64-bit chains as GCC writes them: (r3:r2) op= (r5:r4)
        T("adddi3: 00000000ffffffff + 1", {cmplt(2, 2), addc(2, 4), addc(3, 5)})
            .r(2, kAllOnes)
            .r(3, 0)
            .r(4, 1)
            .r(5, 0)
            .c(1)
            .xr(2, 0)
            .xr(3, 1)
            .xc(0),
        T("adddi3: ffffffffffffffff + ffffffffffffffff", {cmplt(2, 2), addc(2, 4), addc(3, 5)})
            .r(2, kAllOnes)
            .r(3, kAllOnes)
            .r(4, kAllOnes)
            .r(5, kAllOnes)
            .xr(2, 0xFFFFFFFE)
            .xr(3, kAllOnes)
            .xc(1),
        T("subdi3: 0000000100000000 - 1", {cmphs(2, 2), subc(2, 4), subc(3, 5)})
            .r(2, 0)
            .r(3, 1)
            .r(4, 1)
            .r(5, 0)
            .xr(2, kAllOnes)
            .xr(3, 0)
            .xc(1),
        T("subdi3: 0 - 1", {cmphs(2, 2), subc(2, 4), subc(3, 5)})
            .r(2, 0)
            .r(3, 0)
            .r(4, 1)
            .r(5, 0)
            .xr(2, kAllOnes)
            .xr(3, kAllOnes)
            .xc(0),
    };
    check_all(cs);
}

TEST(mcore_multiply_divide) {
    std::vector<Case> cs = {
        op2("mult 3*5", mult(2, 3), 3, 5, 1, 15),
        op2("mult -1*-1", mult(2, 3), kAllOnes, kAllOnes, 0, 1),
        op2("mult 80000000*-1", mult(2, 3), kIntMin, kAllOnes, 1, kIntMin),
        op2("mult 10000*10000: the low word", mult(2, 3), 0x10000, 0x10000, 0, 0),
        op2("mult 7fffffff*7fffffff", mult(2, 3), kIntMax, kIntMax, 1, 1),
        op2("mult 12345678*9abcdef0", mult(2, 3), 0x12345678, 0x9ABCDEF0, 0, 0x242D2080),
        op2("mult deadbeef*-1", mult(2, 3), 0xDEADBEEF, kAllOnes, 1, 0x21524111),
        op2("mult by 0", mult(2, 3), 0xDEADBEEF, 0, 0, 0),
        op1("mult r2, r2: square", mult(2, 2), 0x12345, 1, 0x4B65F099),
        // mulsh: the low half-words, signed, into a 32-bit product. The M340's, not the M210's.
        op2("mulsh 7fff*7fff", mulsh(2, 3), 0x7FFF, 0x7FFF, 0, 0x3FFF0001),
        op2("mulsh 8000*8000", mulsh(2, 3), 0x8000, 0x8000, 1, 0x40000000),
        op2("mulsh 8000*7fff", mulsh(2, 3), 0x8000, 0x7FFF, 0, 0xC0008000),
        op2("mulsh ignores the upper halves", mulsh(2, 3), 0x12340002, 0xABCD0003, 1, 6),
        op2("mulsh ffff*2", mulsh(2, 3), 0x0000FFFF, 2, 0, 0xFFFFFFFE),
        op1("mulsh r2, r2", mulsh(2, 2), 0xFFFFFFFD, 1, 9),
        // By r1, the quotient into rx, toward zero; r1 and C stay
        T("divu 100/7", {divu(2)}).r(2, 100).r(1, 7).xr(2, 14),
        T("divu ffffffff/1", {divu(2)}).r(2, kAllOnes).r(1, 1).c(1).xr(2, kAllOnes),
        T("divu ffffffff/ffffffff", {divu(2)}).r(2, kAllOnes).r(1, kAllOnes).xr(2, 1),
        T("divu 0/5", {divu(2)}).r(2, 0).r(1, 5).c(1).xr(2, 0),
        T("divu 5/ffffffff", {divu(2)}).r(2, 5).r(1, kAllOnes).xr(2, 0),
        T("divu 80000000/2: unsigned", {divu(2)}).r(2, kIntMin).r(1, 2).xr(2, 0x40000000),
        T("divu r1, r1", {divu(1)}).r(1, 0x1234).xr(1, 1),
        T("divs -100/7: toward zero", {divs(2)}).r(2, uint32_t(-100)).r(1, 7).xr(2, uint32_t(-14)),
        T("divs 100/-7", {divs(2)}).r(2, 100).r(1, uint32_t(-7)).c(1).xr(2, uint32_t(-14)),
        T("divs -100/-7", {divs(2)}).r(2, uint32_t(-100)).r(1, uint32_t(-7)).xr(2, 14),
        T("divs 7/-100", {divs(2)}).r(2, 7).r(1, uint32_t(-100)).xr(2, 0),
        T("divs -7/2", {divs(2)}).r(2, uint32_t(-7)).r(1, 2).xr(2, uint32_t(-3)),
        T("divs -1/2", {divs(2)}).r(2, kAllOnes).r(1, 2).xr(2, 0),
        T("divs 80000000/1", {divs(2)}).r(2, kIntMin).r(1, 1).xr(2, kIntMin),
        T("divs 80000000/2", {divs(2)}).r(2, kIntMin).r(1, 2).c(1).xr(2, 0xC0000000),
        T("divs 7fffffff/-1", {divs(2)}).r(2, kIntMax).r(1, kAllOnes).xr(2, 0x80000001),
        // The quotient does not fit: its low 32 bits, and no exception
        T("divs 80000000/-1 overflows to 80000000", {divs(2)})
            .r(2, kIntMin)
            .r(1, kAllOnes)
            .xr(2, kIntMin),
        T("divs r1, r1", {divs(1)}).r(1, uint32_t(-9)).xr(1, 1),
        // By zero the instruction does not complete, and rx stays
        T("divu by 0 faults", {divu(2)}).r(2, 100).r(1, 0).xstop(StopKind::DivideByZero, kCode),
        T("divs by 0 faults", {divs(2)}).r(2, uint32_t(-100)).r(1, 0).c(1).xstop(StopKind::DivideByZero, kCode),
        T("divs 0 by 0 faults", {divs(1)}).r(1, 0).xstop(StopKind::DivideByZero, kCode),
    };
    check_all(cs);
}

TEST(mcore_unary) {
    std::vector<Case> cs = {
        op1("abs 5", abs_(2), 5, 0, 5),
        op1("abs -5", abs_(2), uint32_t(-5), 1, 5),
        op1("abs 0", abs_(2), 0, 1, 0),
        op1("abs -1", abs_(2), kAllOnes, 0, 1),
        op1("abs 7fffffff", abs_(2), kIntMax, 1, kIntMax),
        op1("abs 80000000 has no positive value: unchanged", abs_(2), kIntMin, 0, kIntMin),
        op1("not 0", not_(2), 0, 1, kAllOnes),
        op1("not 12345678", not_(2), 0x12345678, 0, 0xEDCBA987),
        op1("ff1: leading zeros of 00010000", ff1(2), 0x00010000, 0, 15),
        op1("ff1 80000000", ff1(2), kIntMin, 1, 0),
        op1("ff1 1", ff1(2), 1, 0, 31),
        op1("ff1 ffffffff", ff1(2), kAllOnes, 1, 0),
        op1("ff1 0: 32", ff1(2), 0, 0, 32),
        op1("brev 1", brev(2), 1, 0, kIntMin),
        op1("brev 12345678", brev(2), 0x12345678, 1, 0x1E6A2C48),
        op1("brev f0000001", brev(2), 0xF0000001, 0, 0x8000000F),
        op1("brev 0", brev(2), 0, 1, 0),
        op1("zextb", zextb(2), 0x123456F0, 1, 0xF0),
        op1("zexth", zexth(2), 0x1234F678, 0, 0xF678),
        op1("sextb 80", sextb(2), 0x80, 1, 0xFFFFFF80),
        op1("sextb 7f with high bits", sextb(2), 0xFFFFFF7F, 0, 0x7F),
        op1("sexth 8000", sexth(2), 0x00018000, 0, 0xFFFF8000),
        op1("sexth 7fff with high bits", sexth(2), 0xFFFF7FFF, 1, 0x7FFF),
    };
    check_all(cs);
}

TEST(mcore_logic_and_bits) {
    std::vector<Case> cs = {
        op2("and", and_(2, 3), 0xFF00FF00, 0x0FF00FF0, 1, 0x0F000F00),
        op2("andn: rx & ~ry", andn(2, 3), 0xFF00FF00, 0x0FF00FF0, 0, 0xF000F000),
        op2("or", or_(2, 3), 0xFF00FF00, 0x0FF00FF0, 0, 0xFFF0FFF0),
        op2("xor", xor_(2, 3), 0xFF00FF00, 0x0FF00FF0, 1, 0xF0F0F0F0),
        op1("xor r2, r2", xor_(2, 2), 0x1234, 0, 0),
        op1("andn r2, r2", andn(2, 2), 0x1234, 1, 0),
        op1("andi 0", andi(2, 0), kAllOnes, 1, 0),
        op1("andi 31", andi(2, 31), kAllOnes, 0, 31),
        op1("andi 10", andi(2, 10), 0x1234567F, 1, 10),
        op1("bseti 0", bseti(2, 0), 0, 0, 1),
        op1("bseti 31", bseti(2, 31), 0, 1, kIntMin),
        op1("bseti a set bit", bseti(2, 4), 0x10, 0, 0x10),
        op1("bclri 0", bclri(2, 0), kAllOnes, 1, 0xFFFFFFFE),
        op1("bclri 31", bclri(2, 31), kAllOnes, 0, kIntMax),
        op1("bclri a clear bit", bclri(2, 4), 0, 1, 0),
        op1("bgeni 7 (the smallest encodable)", bgeni(2, 7), 0x1234, 0, 0x80),
        op1("bgeni 31", bgeni(2, 31), 0, 1, kIntMin),
        op1("bmaski 8 (the smallest encodable)", bmaski(2, 8), 0, 0, 0xFF),
        op1("bmaski 31", bmaski(2, 31), 0, 1, kIntMax),
        op1("bmaski 32: all ones (the field 0)", bmaski(2, 32), 0, 0, kAllOnes),
        // bgenr: 1 << ry[4:0], or 0 with ry[5] set; the bits above 5 do not count
        op2("bgenr 0", bgenr(2, 3), 0x1234, 0, 1, 1),
        op2("bgenr 31", bgenr(2, 3), 0, 31, 0, kIntMin),
        op2("bgenr 32: 0", bgenr(2, 3), 0, 32, 1, 0),
        op2("bgenr 63: 0", bgenr(2, 3), 0, 63, 0, 0),
        op2("bgenr 64: bit 5 clear, 1 << 0", bgenr(2, 3), 0, 64, 1, 1),
        op2("bgenr ffffffdf: bit 5 clear, 1 << 31", bgenr(2, 3), 0, 0xFFFFFFDF, 0, kIntMin),
        op2("bgenr ffffffff: bit 5 set", bgenr(2, 3), 0, kAllOnes, 1, 0),
        op1("bgenr r2, r2", bgenr(2, 2), 3, 0, 8),
        cmp1("btsti 0 set", btsti(2, 0), 1, 0, 1),
        cmp1("btsti 0 clear", btsti(2, 0), 0xFFFFFFFE, 1, 0),
        cmp1("btsti 31 set", btsti(2, 31), kIntMin, 0, 1),
        cmp1("btsti 31 clear", btsti(2, 31), kIntMax, 1, 0),
        cmp2("tst: some common bit", tst(2, 3), 0xF0, 0x1F, 0, 1),
        cmp2("tst: none", tst(2, 3), 0xF0, 0x0F, 1, 0),
        cmp2("tst 80000000", tst(2, 3), kIntMin, kIntMin, 0, 1),
        cmp2("tst 80000000 7fffffff", tst(2, 3), kIntMin, kIntMax, 1, 0),
        cmp1("tst r2, r2 of 0", tst(2, 2), 0, 1, 0),
        // tstnbz: C = no byte of rx is zero
        cmp1("tstnbz 01010101", tstnbz(2), 0x01010101, 0, 1),
        cmp1("tstnbz 80808080", tstnbz(2), 0x80808080, 0, 1),
        cmp1("tstnbz ffffffff", tstnbz(2), kAllOnes, 0, 1),
        cmp1("tstnbz 0", tstnbz(2), 0, 1, 0),
        cmp1("tstnbz 00ffffff", tstnbz(2), 0x00FFFFFF, 1, 0),
        cmp1("tstnbz ff00ffff", tstnbz(2), 0xFF00FFFF, 1, 0),
        cmp1("tstnbz ffff00ff", tstnbz(2), 0xFFFF00FF, 1, 0),
        cmp1("tstnbz ffffff00", tstnbz(2), 0xFFFFFF00, 1, 0),
    };
    check_all(cs);
}

// By 1..31; lslc, lsrc, asrc and xsr (the immediate 0) by one through C. A count in a register is its bits 5..0: 32..63
// shift everything out, and the bits above do not count.
TEST(mcore_shifts) {
    std::vector<Case> cs = {
        op1("lsli 1", lsli(2, 1), 0x80000001, 1, 2),
        op1("lsli 31", lsli(2, 31), 3, 0, kIntMin),
        op1("lsri 1", lsri(2, 1), kAllOnes, 1, kIntMax),
        op1("lsri 31", lsri(2, 31), kIntMin, 0, 1),
        op1("asri 1", asri(2, 1), 0x80000002, 0, 0xC0000001),
        op1("asri 31 of 80000000", asri(2, 31), kIntMin, 1, kAllOnes),
        op1("asri 31 of 7fffffff", asri(2, 31), kIntMax, 0, 0),
        op1("asri 1 of -1", asri(2, 1), kAllOnes, 1, kAllOnes),
        op1("rotli 1", rotli(2, 1), 0x80000001, 0, 3),
        op1("rotli 16", rotli(2, 16), 0x12345678, 1, 0x56781234),
        op1("rotli 31 (a right rotate by 1)", rotli(2, 31), 3, 0, 0x80000001),
        op1("lslc: C = bit 31", lslc(2), 0x80000001, 0, 2, 1),
        op1("lslc: C = 0", lslc(2), 0x40000000, 1, kIntMin, 0),
        op1("lsrc: C = bit 0", lsrc(2), 0x80000001, 0, 0x40000000, 1),
        op1("lsrc: C = 0", lsrc(2), 2, 1, 1, 0),
        op1("asrc: C = bit 0, the sign kept", asrc(2), 0x80000001, 0, 0xC0000000, 1),
        op1("asrc of -1", asrc(2), kAllOnes, 0, kAllOnes, 1),
        op1("asrc of 2", asrc(2), 2, 1, 1, 0),
        // xsr: a 33-bit right rotate through C
        op1("xsr 3 with C", xsr(2), 3, 1, 0x80000001, 1),
        op1("xsr 2 without C", xsr(2), 2, 0, 1, 0),
        op1("xsr 1 without C", xsr(2), 1, 0, 0, 1),
        op1("xsr 0 with C", xsr(2), 0, 1, kIntMin, 0),
        op2("lsl by 0", lsl(2, 3), 0x80000001, 0, 1, 0x80000001),
        op2("lsl by 1", lsl(2, 3), 0x80000001, 1, 0, 2),
        op2("lsl by 31", lsl(2, 3), 3, 31, 1, kIntMin),
        op2("lsl by 32: 0", lsl(2, 3), 3, 32, 0, 0),
        op2("lsl by 63: 0", lsl(2, 3), kAllOnes, 63, 1, 0),
        op2("lsl by 64: ry[5:0] = 0", lsl(2, 3), 3, 64, 0, 3),
        op2("lsl by 65: ry[5:0] = 1", lsl(2, 3), 3, 65, 1, 6),
        op2("lsl by ffffffe1: ry[5:0] = 33", lsl(2, 3), 3, 0xFFFFFFE1, 0, 0),
        op1("lsl r2, r2", lsl(2, 2), 4, 1, 0x40),
        op2("lsr by 0", lsr(2, 3), 0x80000001, 0, 0, 0x80000001),
        op2("lsr by 1", lsr(2, 3), 0x80000001, 1, 1, 0x40000000),
        op2("lsr by 31", lsr(2, 3), kIntMin, 31, 0, 1),
        op2("lsr by 32: 0", lsr(2, 3), kAllOnes, 32, 1, 0),
        op2("lsr by 63: 0", lsr(2, 3), kIntMin, 63, 0, 0),
        op2("lsr by 64: ry[5:0] = 0", lsr(2, 3), kIntMin, 64, 1, kIntMin),
        op2("lsr by 96: ry[5:0] = 32", lsr(2, 3), kIntMin, 96, 0, 0),
        op2("lsr by 0x101: ry[5:0] = 1", lsr(2, 3), kIntMin, 0x101, 1, 0x40000000),
        op2("asr by 0", asr(2, 3), kIntMin, 0, 0, kIntMin),
        op2("asr by 1", asr(2, 3), kIntMin, 1, 1, 0xC0000000),
        op2("asr by 31", asr(2, 3), kIntMin, 31, 0, kAllOnes),
        op2("asr by 31 positive", asr(2, 3), 0x40000000, 31, 1, 0),
        op2("asr by 32: the sign", asr(2, 3), kIntMin, 32, 0, kAllOnes),
        op2("asr by 32 positive: 0", asr(2, 3), kIntMax, 32, 1, 0),
        op2("asr by 63", asr(2, 3), kIntMin, 63, 0, kAllOnes),
        op2("asr by 64: ry[5:0] = 0", asr(2, 3), kIntMin, 64, 1, kIntMin),
        op2("asr by 66: ry[5:0] = 2", asr(2, 3), kIntMin, 66, 0, 0xE0000000),
        op2("asr by 0x7fffffff: ry[5:0] = 63", asr(2, 3), 0x40000000, kIntMax, 1, 0),
    };
    check_all(cs);
}

TEST(mcore_moves_and_conditionals) {
    std::vector<Case> cs = {
        op2("mov", mov(2, 3), 1, 0xDEADBEEF, 1, 0xDEADBEEF),
        op1("mov r2, r2", mov(2, 2), 0x1234, 0, 0x1234),
        T("mov r0, r15", {mov(0, 15)}).r(15, 0x11223344).xr(0, 0x11223344),
        op1("movi 0", movi(2, 0), kAllOnes, 1, 0),
        op1("movi 127", movi(2, 127), 0, 0, 127),
        T("movi r15", {movi(15, 77)}).xr(15, 77),
        op2("movt with C", movt(2, 3), 1, 2, 1, 2),
        op2("movt without C", movt(2, 3), 1, 2, 0, 1),
        op2("movf with C", movf(2, 3), 1, 2, 1, 1),
        op2("movf without C", movf(2, 3), 1, 2, 0, 2),
        op1("mvc with C", mvc(2), kAllOnes, 1, 1),
        op1("mvc without C", mvc(2), kAllOnes, 0, 0),
        op1("mvcv with C", mvcv(2), kAllOnes, 1, 0),
        op1("mvcv without C", mvcv(2), kAllOnes, 0, 1),
        op1("clrt with C", clrt(2), 9, 1, 0),
        op1("clrt without C", clrt(2), 9, 0, 9),
        op1("clrf with C", clrf(2), 9, 1, 9),
        op1("clrf without C", clrf(2), 9, 0, 0),
        op1("inct with C", inct(2), 9, 1, 10),
        op1("inct without C", inct(2), 9, 0, 9),
        op1("inct ffffffff wraps", inct(2), kAllOnes, 1, 0),
        op1("incf with C", incf(2), 9, 1, 9),
        op1("incf without C: 7fffffff -> 80000000", incf(2), kIntMax, 0, kIntMin),
        op1("dect with C", dect(2), 9, 1, 8),
        op1("dect without C", dect(2), 9, 0, 9),
        op1("dect 0 wraps", dect(2), 0, 1, kAllOnes),
        op1("decf with C", decf(2), 9, 1, 9),
        op1("decf without C", decf(2), kIntMin, 0, kIntMax),
        // decne, decgt, declt: rx - 1, and C from the result, signed for gt and lt
        op1("decne 1 -> 0", decne(2), 1, 1, 0, 0),
        op1("decne 2 -> 1", decne(2), 2, 0, 1, 1),
        op1("decne 0 -> -1", decne(2), 0, 0, kAllOnes, 1),
        op1("decgt 2 -> 1", decgt(2), 2, 0, 1, 1),
        op1("decgt 1 -> 0", decgt(2), 1, 1, 0, 0),
        op1("decgt 0 -> -1", decgt(2), 0, 1, kAllOnes, 0),
        op1("decgt 80000000 -> 7fffffff (wraps positive)", decgt(2), kIntMin, 0, kIntMax, 1),
        op1("decgt 80000001 -> 80000000", decgt(2), 0x80000001, 1, kIntMin, 0),
        op1("declt 0 -> -1", declt(2), 0, 0, kAllOnes, 1),
        op1("declt 1 -> 0", declt(2), 1, 1, 0, 0),
        op1("declt 80000000 -> 7fffffff", declt(2), kIntMin, 1, kIntMax, 0),
        op1("declt 80000001 -> 80000000", declt(2), 0x80000001, 0, kIntMin, 1),
        // xtrbN r1, ry: byte N of ry, 0 the most significant, and C = that byte is not zero
        T("xtrb0", {xtrb(0, 2)}).r(2, 0x12345678).xr(1, 0x12).xc(1),
        T("xtrb1", {xtrb(1, 2)}).r(2, 0x12345678).c(0).xr(1, 0x34).xc(1),
        T("xtrb2", {xtrb(2, 2)}).r(2, 0x12345678).xr(1, 0x56).xc(1),
        T("xtrb3", {xtrb(3, 2)}).r(2, 0x12345678).xr(1, 0x78).xc(1),
        T("xtrb0 of ff......: zero-extended", {xtrb(0, 2)}).r(2, 0xFF000000).xr(1, 0xFF).xc(1),
        T("xtrb3 of a zero byte: C clear", {xtrb(3, 2)})
            .r(2, 0x12345600)
            .c(1)
            .xr(1, 0)
            .xc(0),
        T("xtrb0 of a zero byte in a non-zero word", {xtrb(0, 3)})
            .r(3, 0x00FFFFFF)
            .c(1)
            .xr(1, 0)
            .xc(0),
        T("xtrb2 r1, r1: the source read first", {xtrb(2, 1)}).r(1, 0x00AB0000).c(1).xr(1, 0).xc(0),
        T("xtrb1 r1, r1", {xtrb(1, 1)}).r(1, 0x00AB0000).xr(1, 0xAB).xc(1),
    };
    check_all(cs);
}

TEST(mcore_compares) {
    std::vector<Case> cs = {
        cmp2("cmphs 5 5", cmphs(2, 3), 5, 5, 0, 1),
        cmp2("cmphs 4 5", cmphs(2, 3), 4, 5, 1, 0),
        cmp2("cmphs ffffffff 0", cmphs(2, 3), kAllOnes, 0, 0, 1),
        cmp2("cmphs 0 ffffffff", cmphs(2, 3), 0, kAllOnes, 1, 0),
        cmp2("cmphs 80000000 7fffffff (unsigned)", cmphs(2, 3), kIntMin, kIntMax, 0, 1),
        cmp2("cmphs 7fffffff 80000000", cmphs(2, 3), kIntMax, kIntMin, 1, 0),
        cmp1("cmphs r2, r2", cmphs(2, 2), 0, 0, 1),
        cmp2("cmplt -1 0 (signed)", cmplt(2, 3), kAllOnes, 0, 0, 1),
        cmp2("cmplt 0 -1", cmplt(2, 3), 0, kAllOnes, 1, 0),
        cmp2("cmplt 80000000 7fffffff", cmplt(2, 3), kIntMin, kIntMax, 0, 1),
        cmp2("cmplt 7fffffff 80000000", cmplt(2, 3), kIntMax, kIntMin, 1, 0),
        cmp2("cmplt 5 5", cmplt(2, 3), 5, 5, 1, 0),
        cmp2("cmplt 80000000 80000000", cmplt(2, 3), kIntMin, kIntMin, 1, 0),
        cmp2("cmplt 80000000 80000001", cmplt(2, 3), kIntMin, 0x80000001, 0, 1),
        cmp1("cmplt r2, r2", cmplt(2, 2), 7, 1, 0),
        cmp2("cmpne 5 5", cmpne(2, 3), 5, 5, 1, 0),
        cmp2("cmpne 5 6", cmpne(2, 3), 5, 6, 0, 1),
        cmp2("cmpne 0 80000000", cmpne(2, 3), 0, kIntMin, 0, 1),
        cmp1("cmpne r2, r2", cmpne(2, 2), 7, 1, 0),
        // By 1..32, signed, and with 0..31
        cmp1("cmplti 0 < 1", cmplti(2, 1), 0, 0, 1),
        cmp1("cmplti 1 < 1", cmplti(2, 1), 1, 1, 0),
        cmp1("cmplti 31 < 32", cmplti(2, 32), 31, 0, 1),
        cmp1("cmplti 32 < 32", cmplti(2, 32), 32, 1, 0),
        cmp1("cmplti -1 < 1 (signed)", cmplti(2, 1), kAllOnes, 0, 1),
        cmp1("cmplti 80000000 < 1", cmplti(2, 1), kIntMin, 0, 1),
        cmp1("cmplti 7fffffff < 32", cmplti(2, 32), kIntMax, 1, 0),
        cmp1("cmpnei 0, 0", cmpnei(2, 0), 0, 1, 0),
        cmp1("cmpnei 31, 31", cmpnei(2, 31), 31, 1, 0),
        cmp1("cmpnei 20, 0", cmpnei(2, 0), 0x20, 0, 1),
        cmp1("cmpnei ffffffff, 31", cmpnei(2, 31), kAllOnes, 0, 1),
        cmp1("cmpnei 1f + 2^32k: all 32 bits compared", cmpnei(2, 31), 0x1000001F, 0, 1),
    };
    check_all(cs);
}

// At rx plus the 4-bit field scaled by the size. Big-endian; what is shorter than a word is zero-extended. Every access
// the CPU makes is listed: one for each.
namespace {
uint32_t some_word(uint32_t a) {
    return (uint32_t(some_byte(a)) << 24) | (uint32_t(some_byte(a + 1)) << 16) | (uint32_t(some_byte(a + 2)) << 8) |
           some_byte(a + 3);
}

Access read_of(uint32_t a, unsigned size, uint32_t v) {
    return {false, a, size, v};
}

Access write_of(uint32_t a, unsigned size, uint32_t v) {
    return {true, a, size, v};
}
}  // namespace

TEST(mcore_loads_stores) {
    std::vector<Case> cs = {
        T("ld (rx, 0)", {ld(2, 3, 0)})
            .r(3, 0x8010)
            .mem32(0x8010, 0x81828384)
            .xr(2, 0x81828384)
            .xlog({read_of(0x8010, 4, 0x81828384)}),
        T("ld (rx, 4)", {ld(2, 3, 4)})
            .r(3, 0x8010)
            .mem32(0x8014, 0x01020304)
            .xr(2, 0x01020304)
            .xlog({read_of(0x8014, 4, 0x01020304)}),
        T("ld (rx, 60): the largest", {ld(2, 3, 60)})
            .r(3, 0x8000)
            .mem32(0x803C, 0xA1B2C3D4)
            .xr(2, 0xA1B2C3D4)
            .xlog({read_of(0x803C, 4, 0xA1B2C3D4)}),
        T("ldh (rx, 2)", {ldh(2, 3, 2)})
            .r(3, 0x8010)
            .mem(0x8012, {0x83, 0x84})
            .xr(2, 0x8384)
            .xlog({read_of(0x8012, 2, 0x8384)}),
        T("ldh (rx, 30): the largest, zero-extended", {ldh(2, 3, 30)})
            .r(3, 0x8000)
            .mem(0x801E, {0xF3, 0x84})
            .xr(2, 0xF384)
            .xlog({read_of(0x801E, 2, 0xF384)}),
        T("ldb (rx, 1)", {ldb(2, 3, 1)}).r(3, 0x8010).mem(0x8011, {0x84}).xr(2, 0x84).xlog({read_of(0x8011, 1, 0x84)}),
        T("ldb (rx, 15): the largest, zero-extended", {ldb(2, 3, 15)})
            .r(3, 0x8000)
            .mem(0x800F, {0xFE})
            .xr(2, 0xFE)
            .xlog({read_of(0x800F, 1, 0xFE)}),
        T("ld into its base", {ld(3, 3, 8)}).r(3, 0x8020).mem32(0x8028, 0x11223344).xr(3, 0x11223344),
        T("ld with r0 as the base, into r15", {ld(15, 0, 8)}).r(0, 0x8040).mem32(0x8048, 0x55667788).xr(15, 0x55667788),
        T("ld from the background", {ld(2, 3, 0)}).r(3, 0x80A4).xr(2, some_word(0x80A4)),
        T("st (rx, 0): big-endian", {st(2, 3, 0)})
            .r(2, 0x81828384)
            .r(3, 0x8010)
            .xmem(0x8010, {0x81, 0x82, 0x83, 0x84})
            .xlog({write_of(0x8010, 4, 0x81828384)}),
        T("st (rx, 60)", {st(2, 3, 60)})
            .r(2, 0x01020304)
            .r(3, 0x8000)
            .xmem32(0x803C, 0x01020304)
            .xlog({write_of(0x803C, 4, 0x01020304)}),
        T("sth: the low half-word", {sth(2, 3, 2)})
            .r(2, 0x12345678)
            .r(3, 0x8010)
            .xmem(0x8012, {0x56, 0x78})
            .xlog({write_of(0x8012, 2, 0x5678)}),
        T("sth (rx, 30)", {sth(2, 3, 30)})
            .r(2, 0xFFFF8001)
            .r(3, 0x8000)
            .xmem(0x801E, {0x80, 0x01})
            .xlog({write_of(0x801E, 2, 0x8001)}),
        T("stb: the low byte", {stb(2, 3, 1)})
            .r(2, 0x12345678)
            .r(3, 0x8010)
            .xmem(0x8011, {0x78})
            .xlog({write_of(0x8011, 1, 0x78)}),
        T("stb (rx, 15)", {stb(2, 3, 15)}).r(2, 0xAB).r(3, 0x8000).xmem(0x800F, {0xAB})
            .xlog({write_of(0x800F, 1, 0xAB)}),
        T("st of its base", {st(3, 3, 4)}).r(3, 0x8020).xmem32(0x8024, 0x8020),
        T("st r15 with r0 as the base", {st(15, 0, 0)}).r(0, 0x8030).r(15, 0xCAFEF00D).xmem32(0x8030, 0xCAFEF00D),
        T("st then ld", {st(2, 3, 0), ld(4, 3, 0), ldh(5, 3, 2), ldb(6, 3, 3)})
            .r(2, 0x81828384)
            .r(3, 0x8050)
            .xmem32(0x8050, 0x81828384)
            .xr(4, 0x81828384)
            .xr(5, 0x8384)
            .xr(6, 0x84),
        // A misaligned address goes to the environment as it is: the machine refuses it
        T("ld at a misaligned address: passed on", {ld(2, 3, 0)})
            .r(3, 0x8002)
            .mem(0x8002, {1, 2, 3, 4})
            .xr(2, 0x01020304)
            .xlog({read_of(0x8002, 4, 0x01020304)}),
        T("sth at an odd address: passed on", {sth(2, 3, 0)})
            .r(2, 0xBEEF)
            .r(3, 0x8011)
            .xmem(0x8011, {0xBE, 0xEF})
            .xlog({write_of(0x8011, 2, 0xBEEF)}),
    };
    check_all(cs);
}

// The registers from rf to r15 at r0, ascending, and r4..r7 at ry. The address is the base's value before the
// instruction. The forms the GNU assembler does not take run on the hardware (measured): from r0 all 16 registers, from
// r15 17 words, r15 and then r0..r15.
TEST(mcore_block_transfers) {
    std::vector<Access> stm_log, ldm_log, ldq_log;
    Case stm_all = T("stm r1-r15", {stm(1)}).r(0, 0x8000);
    Case ldm_all = T("ldm r1-r15", {ldm(1)}).r(0, 0x8040);

    for (unsigned i = 1; i < 16; i++) {
        const uint32_t store_address = 0x8000 + 4 * (i - 1);
        const uint32_t load_address = 0x8040 + 4 * (i - 1);
        stm_all.xmem32(store_address, some_register(i));
        stm_log.push_back(write_of(store_address, 4, some_register(i)));
        ldm_all.xr(i, some_word(load_address));
        ldm_log.push_back(read_of(load_address, 4, some_word(load_address)));
    }

    stm_all.xlog(stm_log);
    ldm_all.xlog(ldm_log);
    Case ldq_r2 = T("ldq r4-r7, (r2)", {ldq(2)}).r(2, 0x8010);

    for (unsigned i = 0; i < 4; i++) {
        ldq_r2.xr(4 + i, some_word(0x8010 + 4 * i));
        ldq_log.push_back(read_of(0x8010 + 4 * i, 4, some_word(0x8010 + 4 * i)));
    }

    ldq_r2.xlog(ldq_log);
    std::vector<Case> cs = {
        stm_all,
        ldm_all,
        T("stm r14-r15", {stm(14)})
            .r(0, 0x80F8)
            .r(14, 0x14141414)
            .r(15, 0x15151515)
            .xmem32(0x80F8, 0x14141414)
            .xmem32(0x80FC, 0x15151515)
            .xlog({write_of(0x80F8, 4, 0x14141414), write_of(0x80FC, 4, 0x15151515)}),
        T("ldm r14-r15", {ldm(14)})
            .r(0, 0x8080)
            .mem32(0x8080, 0xE0E0E0E0)
            .mem32(0x8084, 0xF0F0F0F0)
            .xr(14, 0xE0E0E0E0)
            .xr(15, 0xF0F0F0F0),
        T("ldm r8-r15 then stm r8-r15 elsewhere", {ldm(8), movi(1, 32), addu(0, 1), stm(8)})
            .r(0, 0x8000)
            .xr(1, 32)
            .xr(0, 0x8020)
            .xmem32(0x8020, some_word(0x8000))
            .xmem32(0x8024, some_word(0x8004))
            .xmem32(0x8028, some_word(0x8008))
            .xmem32(0x802C, some_word(0x800C))
            .xmem32(0x8030, some_word(0x8010))
            .xmem32(0x8034, some_word(0x8014))
            .xmem32(0x8038, some_word(0x8018))
            .xmem32(0x803C, some_word(0x801C))
            .xr(8, some_word(0x8000))
            .xr(9, some_word(0x8004))
            .xr(10, some_word(0x8008))
            .xr(11, some_word(0x800C))
            .xr(12, some_word(0x8010))
            .xr(13, some_word(0x8014))
            .xr(14, some_word(0x8018))
            .xr(15, some_word(0x801C)),
        ldq_r2,
        T("ldq with r0 as the base", {ldq(0)})
            .r(0, 0x8020)
            .xr(4, some_word(0x8020))
            .xr(5, some_word(0x8024))
            .xr(6, some_word(0x8028))
            .xr(7, some_word(0x802C)),
        T("ldq with r15 as the base", {ldq(15)})
            .r(15, 0x80F0)
            .xr(4, some_word(0x80F0))
            .xr(5, some_word(0x80F4))
            .xr(6, some_word(0x80F8))
            .xr(7, some_word(0x80FC)),
        T("stq r4-r7, (r3)", {stq(3)})
            .r(3, 0x8010)
            .r(4, 4)
            .r(5, 5)
            .r(6, 6)
            .r(7, 7)
            .xmem32(0x8010, 4)
            .xmem32(0x8014, 5)
            .xmem32(0x8018, 6)
            .xmem32(0x801C, 7)
            .xlog({write_of(0x8010, 4, 4), write_of(0x8014, 4, 5), write_of(0x8018, 4, 6), write_of(0x801C, 4, 7)}),
        T("stq with r8 as the base", {stq(8)})
            .r(8, 0x80E0)
            .xmem32(0x80E0, some_register(4))
            .xmem32(0x80E4, some_register(5))
            .xmem32(0x80E8, some_register(6))
            .xmem32(0x80EC, some_register(7)),
        T("stq then ldq", {stq(1), movi(4, 0), movi(5, 0), ldq(1)})
            .r(1, 0x8040)
            .xmem32(0x8040, some_register(4))
            .xmem32(0x8044, some_register(5))
            .xmem32(0x8048, some_register(6))
            .xmem32(0x804C, some_register(7)),
    };
    check_all(cs);

    // what the GNU assembler does not take (measured)
    Case ldm_r0 = T("ldm r0-r15", {uint16_t(0x0060)}).r(0, 0x8040);
    Case stm_r0 = T("stm r0-r15", {uint16_t(0x0070)}).r(0, 0x8000);
    Case ldm_r15 =
        T("ldm r15, r0-r15: 17 words", {uint16_t(0x006F)}).r(0, 0x8040);
    Case stm_r15 =
        T("stm r15, r0-r15: 17 words", {uint16_t(0x007F)}).r(0, 0x8000);
    std::vector<Access> ldm_r0_log, stm_r0_log, ldm_r15_log, stm_r15_log;

    for (unsigned i = 0; i < 16; i++) {
        const uint32_t load_address = 0x8040 + 4 * i;
        const uint32_t store_address = 0x8000 + 4 * i;
        const uint32_t stored = i == 0 ? 0x8000 : some_register(i);
        ldm_r0.xr(i, some_word(load_address));
        ldm_r0_log.push_back(read_of(load_address, 4, some_word(load_address)));
        stm_r0.xmem32(store_address, stored);
        stm_r0_log.push_back(write_of(store_address, 4, stored));
    }

    for (unsigned k = 0; k < 17; k++) {
        const unsigned reg = (15 + k) % 16;
        const uint32_t load_address = 0x8040 + 4 * k;
        const uint32_t store_address = 0x8000 + 4 * k;
        const uint32_t stored = reg == 0 ? 0x8000 : some_register(reg);
        ldm_r15_log.push_back(read_of(load_address, 4, some_word(load_address)));
        stm_r15.xmem32(store_address, stored);
        stm_r15_log.push_back(write_of(store_address, 4, stored));
    }

    for (unsigned i = 0; i < 15; i++) {
        ldm_r15.xr(i, some_word(0x8044 + 4 * i));
    }

    ldm_r15.xr(15, some_word(0x8040 + 4 * 16));
    Case ldq_r5 = T("ldq r4-r7, (r5): the base's word 1 in r5", {uint16_t(0x0045)})
                      .r(5, 0x8010);
    Case stq_r4 = T("stq r4-r7, (r4)", {uint16_t(0x0054)}).r(4, 0x8020);
    std::vector<Access> ldq_r5_log, stq_r4_log;

    for (unsigned i = 0; i < 4; i++) {
        const uint32_t load_address = 0x8010 + 4 * i;
        const uint32_t store_address = 0x8020 + 4 * i;
        const uint32_t stored = i == 0 ? 0x8020 : some_register(4 + i);
        ldq_r5.xr(4 + i, some_word(load_address));
        ldq_r5_log.push_back(read_of(load_address, 4, some_word(load_address)));
        stq_r4.xmem32(store_address, stored);
        stq_r4_log.push_back(write_of(store_address, 4, stored));
    }

    check_all({ldm_r0.xlog(ldm_r0_log), stm_r0.xlog(stm_r0_log), ldm_r15.xlog(ldm_r15_log), stm_r15.xlog(stm_r15_log),
               ldq_r5.xlog(ldq_r5_log), stq_r4.xlog(stq_r4_log)});
}

// The word at (pc + 2 + 4 * d8) & ~3: the rounding depends on the pc's alignment, so each runs at both.
TEST(mcore_literal_pool) {
    const uint32_t base = kCode;
    const uint32_t base_at_2_mod_4 = kCode + 2;
    std::vector<Case> cs = {
        T("lrw at 4000, d8 0: its own word and the next", {lrw(2, base, base), movi(3, 1)})
            .xr(2, (uint32_t(lrw(2, base, base)) << 16) | movi(3, 1))
            .xr(3, 1)
            .xlog({read_of(base, 4, (uint32_t(lrw(2, base, base)) << 16) | movi(3, 1))}),
        T("lrw at 4002, d8 0: the next two words",
          {movi(3, 1), lrw(2, base_at_2_mod_4, base_at_2_mod_4 + 2), movi(4, 5), movi(5, 6)})
            .xr(3, 1)
            .xr(2, (uint32_t(movi(4, 5)) << 16) | movi(5, 6))
            .xr(4, 5)
            .xr(5, 6),
        T("lrw at 4000, d8 255: 43fc", {lrw(14, base, base + 1020)})
            .at(base + 1020, {0xCAFE, 0xBABE})
            .xr(14, 0xCAFEBABE)
            .xlog({read_of(base + 1020, 4, 0xCAFEBABE)}),
        T("lrw at 4002, d8 255: 4400", {movi(3, 1), lrw(1, base_at_2_mod_4, base_at_2_mod_4 + 2 + 1020)})
            .at(base_at_2_mod_4 + 2 + 1020, {0x1234, 0x5678})
            .xr(3, 1)
            .xr(1, 0x12345678)
            .xlog({read_of(base_at_2_mod_4 + 2 + 1020, 4, 0x12345678)}),
        T("lrw at 4002, d8 1",
          {movi(3, 1), lrw(7, base_at_2_mod_4, base + 8), br(base + 4, base + 12), 0, 0xFFFF, 0xFFFE})
            .xr(3, 1)
            .xr(7, 0xFFFFFFFE),
        T("jmpi at 4000 through 4004", {jmpi(base, base + 4), movi(2, 1), 0x0000, 0x4100})
            .at(0x4100, {movi(3, 7)})
            .xr(3, 7)
            .to(0x4102)
            .xlog({read_of(base + 4, 4, 0x4100)}),
        T("jmpi at 4002 through 4004", {movi(2, 1), jmpi(base_at_2_mod_4, base_at_2_mod_4 + 2), 0x0000, 0x4100})
            .at(0x4100, {movi(3, 7)})
            .xr(2, 1)
            .xr(3, 7)
            .to(0x4102),
        T("jmpi at 4002, d8 255: 4400", {movi(2, 1), jmpi(base_at_2_mod_4, base_at_2_mod_4 + 2 + 1020)})
            .at(base_at_2_mod_4 + 2 + 1020, {0x0000, 0x4200})
            .at(0x4200, {movi(3, 7)})
            .xr(2, 1)
            .xr(3, 7)
            .to(0x4202),
        T("jsri at 4000: r15 = 4002", {jsri(base, base + 4), movi(2, 1), 0x0000, 0x4100})
            .at(0x4100, {movi(3, 7)})
            .xr(3, 7)
            .xr(15, base + 2)
            .to(0x4102),
        T("jsri at 4002: r15 = 4004", {movi(2, 1), jsri(base_at_2_mod_4, base_at_2_mod_4 + 2), 0x0000, 0x4100})
            .at(0x4100, {movi(3, 7)})
            .xr(2, 1)
            .xr(3, 7)
            .xr(15, base_at_2_mod_4 + 2)
            .to(0x4102),
    };

    check_all(cs);
}

// To pc + 2 + 2 * d11, -1024..1023; each at its limits. bsr leaves pc + 2 in r15.
TEST(mcore_branches) {
    const uint32_t base = kCode;
    const uint32_t fwd = base + 2 + 2046, back = base + 2 - 2048;  // 0x4800, 0x3802
    std::vector<Case> cs = {
        T("bt taken", {bt(base, base + 6), movi(2, 1), movi(3, 1), movi(4, 1)}).c(1).xr(4, 1),
        T("bt not taken", {bt(base, base + 6), movi(2, 1), movi(3, 1), movi(4, 1)}).c(0).xr(2, 1).xr(3, 1).xr(4, 1),
        T("bf taken", {bf(base, base + 6), movi(2, 1), movi(3, 1), movi(4, 1)}).c(0).xr(4, 1),
        T("bf not taken", {bf(base, base + 6), movi(2, 1), movi(3, 1), movi(4, 1)}).c(1).xr(2, 1).xr(3, 1).xr(4, 1),
        T("br", {br(base, base + 4), movi(2, 1), movi(3, 1)}).c(1).xr(3, 1),
        T("bt backwards", {br(base, base + 6), movi(2, 1), br(base + 4, base + 8), bt(base + 6, base + 2)})
            .c(1)
            .xr(2, 1),
        T("bf backwards", {br(base, base + 6), movi(2, 1), br(base + 4, base + 8), bf(base + 6, base + 2)})
            .c(0)
            .xr(2, 1),
        T("bt +2046, the forward limit", {bt(base, fwd)}).at(fwd, {movi(2, 1)}).c(1).xr(2, 1).to(fwd + 2),
        T("bf +2046", {bf(base, fwd)}).at(fwd, {movi(2, 1)}).c(0).xr(2, 1).to(fwd + 2),
        T("br +2046", {br(base, fwd)}).at(fwd, {movi(2, 1)}).xr(2, 1).to(fwd + 2),
        T("bsr +2046", {bsr(base, fwd)}).at(fwd, {movi(2, 1)}).xr(2, 1).xr(15, base + 2).to(fwd + 2),
        T("bt -2048, the backward limit", {bt(base, back)}).at(back, {movi(2, 1)}).c(1).xr(2, 1).to(back + 2),
        T("bf -2048", {bf(base, back)}).at(back, {movi(2, 1)}).c(0).xr(2, 1).to(back + 2),
        T("br -2048", {br(base, back)}).at(back, {movi(2, 1)}).xr(2, 1).to(back + 2),
        T("bsr -2048", {bsr(base, back)}).at(back, {movi(2, 1)}).xr(2, 1).xr(15, base + 2).to(back + 2),
        T("bt -2048 not taken", {bt(base, back)}).at(back, {movi(2, 1)}).c(0).to(base + 2),
        T("bsr then jmp r15 back", {bsr(base, base + 6), movi(2, 1), br(base + 4, base + 10), movi(3, 1), jmp(15)})
            .xr(2, 1)
            .xr(3, 1)
            .xr(15, base + 2)
            .to(base + 10),
        // To the register's value, read before r15 is written
        T("jmp", {jmp(3), movi(2, 1)}).r(3, 0x4100).at(0x4100, {movi(4, 1)}).xr(4, 1).to(0x4102),
        T("jmp r0", {jmp(0)}).r(0, 0x4100).at(0x4100, {movi(4, 1)}).xr(4, 1).to(0x4102),
        T("jsr", {jsr(3), movi(2, 1)}).r(3, 0x4100).at(0x4100, {movi(4, 1)}).xr(4, 1).xr(15, base + 2).to(0x4102),
        T("jsr r14", {movi(2, 1), jsr(14)})
            .r(14, 0x4100)
            .at(0x4100, {movi(4, 1)})
            .xr(2, 1)
            .xr(4, 1)
            .xr(15, base + 4)
            .to(0x4102),
        // (the GNU assembler does not take it; to r15's value before the call, measured)
        T("jsr r15", {movi(2, 1), uint16_t(0x00DF)})
            .r(15, 0x4100)
            .at(0x4100, {movi(4, 1)})
            .xr(2, 1)
            .xr(4, 1)
            .xr(15, base + 4)
            .to(0x4102),
        // 0x000C and 0x000D are in no manual (measured): r12 - 1, and a jump into a table at the pc's 16 KB block, 8 KB
        // on for 0x000D, at entry r4 & 0xFF of 32 bytes each, 8 on with r12 negative
        T("0x000C: entry r4", {uint16_t(0x000C)})
            .r(4, 0x12345602)
            .r(12, 5)
            .at(0x4040, {movi(2, 1)})
            .xr(2, 1)
            .xr(12, 4)
            .to(0x4042),
        T("0x000D: the second 8 KB", {uint16_t(0x000D)})
            .r(4, 0)
            .r(12, 0)
            .at(0x6000, {movi(2, 1)})
            .xr(2, 1)
            .xr(12, 0xFFFFFFFF)
            .to(0x6002),
        T("0x000C: r12 negative, entry +8", {uint16_t(0x000C)})
            .r(4, 7)
            .r(12, 0x80000000)
            .at(0x4008, {movi(2, 1)})
            .xr(2, 1)
            .xr(12, 0x7FFFFFFF)
            .to(0x400A),
        // loopt is in the M210's manual ("decrement with C-bit update and branch"), and the SC560002's core traps it as
        // an illegal instruction (measured). GCC does not emit it.
        T("loopt is illegal on this core, C set", {movi(2, 1), loopt(3, base + 2, base)})
            .r(3, 3)
            .c(1)
            .xr(2, 1)
            .xr(3, 3)
            .xc(1)
            .xstop(StopKind::Unsupported, base + 2)
            .xword(loopt(3, base + 2, base)),
        T("loopt is illegal on this core, C clear", {loopt(4, base, base)})
            .r(4, 2)
            .c(0)
            .xr(4, 2)
            .xc(0)
            .xstop(StopKind::Unsupported, base)
            .xword(loopt(4, base, base)),
    };
    check_all(cs);
}

// How a run ends besides at what the environment says
TEST(mcore_stops) {
    const uint32_t base = kCode;
    std::vector<Case> cs = {
        // (bit 0 of a target does not count)
        T("jmp r14 to the sentinel's address is a jump", {jmp(14)})
            .r(14, 0xFFFFFFFF)
            .xstop(StopKind::Fetch, 0xFFFFFFFE)
            .xvalue(0xFFFFFFFE),
        T("br to itself: halt", {br(base, base)}).xstop(StopKind::Halt, base),
        // (a cycle for each)
        T("the cycle limit", {movi(2, 1), br(base + 2, base)})
            .xr(2, 1)
            .lim(3)
            .xstop(StopKind::Limit, base + 2),
        T("an undefined word", {movi(2, 1), 0x0010})
            .xr(2, 1)
            .xstop(StopKind::Unsupported, base + 2)
            .xword(0x0010),
        T("a fetch outside the image", {jmp(3)})
            .r(3, 0x20000)
            .xstop(StopKind::Fetch, 0x20000)
            .xvalue(0x20000),
    };
    check_all(cs);
}

// The PSR has C in bit 0 and AF in bit 1, which swaps the files; its bits 2, 3, 5, 11, 13, 23 and 30 read 0. VBR has
// the bits 31..10, and GSR cannot be written (all measured).
TEST(mcore_control_registers) {
    const uint32_t base = kCode;
    std::vector<Case> cs = {
        T("mfcr psr: S and C", {mfcr(2, 0)}).c(1).xr(2, 0x80000001),
        T("mfcr psr: AF", {mfcr(2, 0)}).psr(0x80000002).xr(2, 0x80000002),
        T("mfcr psr after a compare", {cmpne(3, 4), mfcr(2, 0)}).xr(2, 0x80000001).xc(1),
        T("mtcr psr: C from bit 0", {mtcr(2, 0)}).r(2, 0x80000001).xc(1),
        T("mtcr psr: C cleared", {mtcr(2, 0)}).r(2, 0x80000000).c(1).xc(0),
        T("mtcr psr: the other bits", {mtcr(2, 0), mfcr(3, 0)}).r(2, 0x80000150).xr(3, 0x80000150).xpsr(0x80000150),
        T("mtcr psr: the writable bits", {mtcr(2, 0), mfcr(3, 0)})
            .r(2, 0xFFFFFFFD)
            .xr(3, 0xBF7FD7D1)
            .xpsr(0xBF7FD7D1),
        // The instructions after it see the other file, and the old one is kept
        T("mtcr psr AF 0 -> 1", {mtcr(2, 0), mov(3, 4)}).r(2, 0x80000002).xaf(1).xr(3, some_alternate(4)),
        T("mtcr psr AF 1 -> 0", {mtcr(5, 0), mov(3, 4)}).psr(0x80000002).r(5, 0x80000000).xaf(0)
            .xr(3, some_alternate(4)),
        T("mtcr psr AF 1 -> 1: no swap", {mtcr(5, 0), mov(3, 4)})
            .psr(0x80000002)
            .r(5, 0x80000003)
            .xc(1)
            .xr(3, some_register(4)),
        T("mfcr psr in the other file", {mtcr(2, 0), mfcr(6, 0)}).r(2, 0x80000003).xaf(1).xc(1).xr(6, 0x80000003),
    };

    for (unsigned n = 1; n < 13; n++) {
        const std::string name(control_register_name(n));
        cs.push_back(T("mfcr " + name, {mfcr(7, n)}).xr(7, some_control(n)));
        if (n == control::kVbr) {
            cs.push_back(T("mtcr vbr: bits 31..10", {mtcr(2, n), mfcr(3, n)})
                             .r(2, 0x135703FFu)
                             .xcr(n, 0x13570000u)
                             .xr(3, 0x13570000u));
            continue;
        }

        if (n == control::kGsr) {
            cs.push_back(T("mtcr gsr: read-only", {mtcr(2, n), mfcr(3, n)})
                             .r(2, 0x13570000u | n)
                             .xr(3, some_control(n)));
            continue;
        }

        cs.push_back(T("mtcr " + name + " then mfcr", {mtcr(2, n), mfcr(3, n)})
                         .r(2, 0x13570000u | n)
                         .xcr(n, 0x13570000u | n)
                         .xr(3, 0x13570000u | n));
    }

    // The environment is told of every mtcr
    cs.push_back(T("mtcr hook", {mtcr(2, 0), mtcr(3, 11)})
                     .r(2, kSupervisor)
                     .r(3, 0x99)
                     .xcr(11, 0x99)
                     .xtold({{Told::What::Mtcr, 0, kSupervisor, base}, {Told::What::Mtcr, 11, 0x99, base + 2}}));
    // There are 13. (mfcr of 31 would be psrclr and psrset.)
    for (unsigned n : {13u, 20u, 30u}) {
        check_case(T("mfcr cr" + std::to_string(n) + " is undefined", {mfcr(2, n)}).xstop(StopKind::Unsupported, base));
    }

    for (unsigned n : {13u, 20u, 31u}) {
        check_case(T("mtcr cr" + std::to_string(n) + " is undefined", {mtcr(2, n)}).xstop(StopKind::Unsupported, base));
    }

    check_all(cs);
}

// af (the field 0) switches the file; ie, fe and ee are the environment's.
TEST(mcore_psrset_psrclr) {
    const uint32_t base = kCode;
    std::vector<Case> cs = {
        T("psrset af", {psrset(kAf), mov(3, 4)}).xaf(1).xr(3, some_alternate(4)).xtold({{Told::What::Psr, 1, 0, base}}),
        T("psrclr af", {psrclr(kAf), mov(3, 4)})
            .psr(0x80000002)
            .xaf(0)
            .xr(3, some_alternate(4))
            .xtold({{Told::What::Psr, 0, 0, base}}),
        T("psrset af when set: no swap", {psrset(kAf), mov(3, 4)}).psr(0x80000002).xr(3, some_register(4)),
        T("psrclr af when clear: no swap", {psrclr(kAf), mov(3, 4)}).xr(3, some_register(4)),
        T("psrset ie,fe,ee: the environment's", {psrset(kIe | kFe | kEe)}).xtold({{Told::What::Psr, 1, 7, base}}),
        T("psrclr ie: the environment's", {psrclr(kIe)}).xtold({{Told::What::Psr, 0, 1, base}}),
        T("psrclr fe,ee", {psrclr(kFe | kEe)}).xtold({{Told::What::Psr, 0, 6, base}}),
    };

    check_all(cs);
}

// The pc from EPC and the PSR from EPSR, or from FPC and FPSR, and with it the file
TEST(mcore_rte_rfi) {
    std::vector<Case> cs = {
        T("rte", {mtcr(2, 4), mtcr(3, 2), rte()})
            .at(0x4100, {movi(4, 1)})
            .r(2, 0x4100)
            .r(3, 0x80000001)
            .xcr(4, 0x4100)
            .xcr(2, 0x80000001)
            .xc(1)
            .xr(4, 1)
            .to(0x4102),
        T("rte to the other file", {mtcr(2, 4), mtcr(3, 2), rte()})
            .at(0x4100, {mov(5, 6)})
            .r(2, 0x4100)
            .r(3, 0x80000002)
            .xcr(4, 0x4100)
            .xcr(2, 0x80000002)
            .xaf(1)
            .xr(5, some_alternate(6))
            .to(0x4102),
        T("rfi", {mtcr(2, 5), mtcr(3, 3), rfi()})
            .at(0x4100, {movi(4, 1)})
            .r(2, 0x4100)
            .r(3, 0x80000141)
            .xcr(5, 0x4100)
            .xcr(3, 0x80000141)
            .xpsr(0x80000141)
            .xr(4, 1)
            .to(0x4102),
        // (bit 0 of EPC and FPC does not count, and the PSR gets the bits it has; measured)
        T("rte to an odd EPC: the even address", {mtcr(2, 4), mtcr(3, 2), rte()})
            .at(0x4100, {movi(4, 1)})
            .r(2, 0x4101)
            .r(3, 0x80000000)
            .xcr(4, 0x4101)
            .xcr(2, 0x80000000)
            .xr(4, 1)
            .to(0x4102),
        T("rfi to an odd FPC: the even address", {mtcr(2, 5), mtcr(3, 3), rfi()})
            .at(0x4100, {movi(4, 1)})
            .r(2, 0x4101)
            .r(3, 0x80000000)
            .xcr(5, 0x4101)
            .xcr(3, 0x80000000)
            .xr(4, 1)
            .to(0x4102),
        T("rte: the PSR's writable bits", {mtcr(2, 4), mtcr(3, 2), rte()})
            .at(0x4100, {movi(4, 1)})
            .r(2, 0x4100)
            .r(3, 0xC080082C)
            .xcr(4, 0x4100)
            .xcr(2, 0xC080082C)
            .xpsr(0x80000000)
            .xr(4, 1)
            .to(0x4102),
        T("rfi to the other file and back", {mtcr(2, 5), mtcr(3, 3), rfi()})
            .at(0x4100, {mov(5, 6)})
            .psr(0x80000003)
            .r(2, 0x4100)
            .r(3, 0x80000000)
            .xcr(5, 0x4100)
            .xcr(3, 0x80000000)
            .xaf(0)
            .xc(0)
            .xr(5, some_alternate(6))
            .to(0x4102),
    };
    check_all(cs);
}

// What goes to the environment; sync does nothing, and idly4 sets C (measured).
TEST(mcore_traps_and_special) {
    const uint32_t base = kCode;
    std::vector<Case> cs;

    for (unsigned n = 0; n < 4; n++) {
        cs.push_back(T("trap " + std::to_string(n), {movi(2, 1), trap(n)})
                         .xr(2, 1)
                         .xstop(Why::Told, base + 2)
                         .xword(trap(n))
                         .xtold({{Told::What::Trap, n, 0, base + 2}}));
    }

    Case tr =
        T("trap that resumes", {trap(1), movi(2, 1)}).xr(2, 1).xtold({{Told::What::Trap, 1, 0, base}});
    tr.goes_on();
    cs.push_back(tr);
    const std::pair<Op, uint16_t> sp[] = {
        {Op::Bkpt, bkpt()}, {Op::Stop, stop()}, {Op::Wait, wait()}, {Op::Doze, doze()}};
    for (auto [op, w] : sp) {
        cs.push_back(T(std::string(op_name(op)) + " goes to the environment", {movi(2, 1), w})
                         .xr(2, 1)
                         .xstop(Why::Told, base + 2)
                         .xword(w)
                         .xtold({{Told::What::Special, uint32_t(op), 0, base + 2}}));
    }

    cs.push_back(T("sync", {sync(), movi(2, 1)}).xr(2, 1));
    cs.push_back(
        T("idly4 sets C", {idly4(), movi(2, 1)}).xr(2, 1).xc(1));
    cs.push_back(T("idly4 with C set", {idly4()}).c(1).xc(1));
    check_all(cs);
}

// An access the environment refuses ends the instruction there: a load does not write its register, a store writes
// nothing, and the transfers of several registers stop at the word refused, those before it done: after the handler the
// whole instruction runs again.
TEST(mcore_environment) {
    const uint32_t base = kCode;
    std::vector<Case> cs = {
        T("ld refused: rz kept", {ld(2, 3, 4)}).r(3, 0x8010).refuse(0x8014).xstop(Why::Refused, base).xvalue(0x8014),
        T("ldh refused", {ldh(2, 3, 2)}).r(3, 0x8010).refuse(0x8012).xstop(Why::Refused, base).xvalue(0x8012),
        T("ldb refused", {ldb(2, 3, 1)}).r(3, 0x8010).refuse(0x8011).xstop(Why::Refused, base).xvalue(0x8011),
        T("st refused: nothing stored", {st(2, 3, 0)}).r(3, 0x8010).refuse(0x8012)
            .xstop(Why::Refused, base).xvalue(0x8010),
        T("sth refused", {sth(2, 3, 0)}).r(3, 0x8010).refuse(0x8011).xstop(Why::Refused, base).xvalue(0x8010),
        T("stb refused", {stb(2, 3, 3)}).r(3, 0x8010).refuse(0x8013).xstop(Why::Refused, base).xvalue(0x8013),
        T("ldm refused at its third word", {ldm(12)})
            .r(0, 0x8040)
            .refuse(0x8048)
            .xr(12, some_word(0x8040))
            .xr(13, some_word(0x8044))
            .xstop(Why::Refused, base)
            .xvalue(0x8048),
        T("stm refused at its third word", {stm(12)})
            .r(0, 0x8040)
            .refuse(0x8048)
            .xmem32(0x8040, some_register(12))
            .xmem32(0x8044, some_register(13))
            .xstop(Why::Refused, base)
            .xvalue(0x8048),
        T("ldq refused at its second word", {ldq(2)})
            .r(2, 0x8040)
            .refuse(0x8044)
            .xr(4, some_word(0x8040))
            .xstop(Why::Refused, base)
            .xvalue(0x8044),
        T("stq refused at its second word", {stq(2)})
            .r(2, 0x8040)
            .refuse(0x8044)
            .xmem32(0x8040, some_register(4))
            .xstop(Why::Refused, base)
            .xvalue(0x8044),
        T("lrw refused: rz kept", {lrw(2, base, base + 4), 0, 0, 0})
            .refuse(base + 4)
            .xstop(Why::Refused, base)
            .xvalue(base + 4),
        T("jmpi refused", {jmpi(base, base + 4), 0, 0, 0}).refuse(base + 4).xstop(Why::Refused, base).xvalue(base + 4),
        T("jsri refused: r15 kept", {jsri(base, base + 4), 0, 0, 0})
            .refuse(base + 4)
            .xstop(Why::Refused, base)
            .xvalue(base + 4),
        // The environment stops the run when told: the instruction is done
        T("mtcr whose hook stops", {mtcr(2, 11), movi(3, 1)})
            .r(2, 0x77)
            .tell_stop()
            .xcr(11, 0x77)
            .xstop(Why::Told, base),
        T("psrset af whose hook stops", {psrset(kAf), movi(3, 1)}).tell_stop().xaf(1).xstop(Why::Told, base),
    };
    // In user mode the instruction does not run, and the environment says where it goes on; here at 0x4100
    const std::pair<const char*, uint16_t> sup[] = {
        {"mfcr", mfcr(2, 0)}, {"mtcr", mtcr(2, 11)}, {"psrset", psrset(kIe)}, {"psrclr", psrclr(kAf)}, {"rte", rte()},
        {"rfi", rfi()},       {"stop", stop()},      {"wait", wait()},        {"doze", doze()},
    };

    for (auto [name, w] : sup) {
        cs.push_back(T(std::string(name) + " in user mode", {w, movi(3, 1)})
                         .at(0x4100, {movi(5, 1)})
                         .psr(0x40)
                         .handled_at(0x4100)
                         .xr(5, 1)
                         .to(0x4102)
                         .xtold({{Told::What::Privilege, 0, 0, base}}));
    }

    cs.push_back(T("mfcr in user mode, the environment stops", {mfcr(2, 0)})
                     .psr(0)
                     .xstop(Why::Told, base)
                     .xtold({{Told::What::Privilege, 0, 0, base}}));
    cs.push_back(T("mfcr in supervisor mode", {mfcr(2, 0)}).handled_at(0x4100).xr(2, kSupervisor));
    cs.push_back(T("mtcr in supervisor mode", {mtcr(2, 11)})
                     .r(2, 5)
                     .handled_at(0x4100)
                     .xcr(11, 5)
                     .xtold({{Told::What::Mtcr, 11, 5, base}}));
    cs.push_back(T("user mode: the others execute", {movi(2, 1), mvc(3), sync(), idly4(), trap(1)})
                     .psr(0)
                     .handled_at(0x4100)
                     .xr(2, 1)
                     .xr(3, 0)
                     .xc(1)
                     .xstop(Why::Told, base + 8)
                     .xtold({{Told::What::Trap, 1, 0, base + 8}}));
    check_all(cs);
}

// A checker that cannot fail proves nothing: an engine that inverts C after the first instruction is found out in the
// cases that are longer.
TEST(mcore_cases_catch_a_broken_engine) {
    const auto broken = [](CpuState& s, Env& env, uint32_t pc, uint64_t limit) {
        const Stop first = interpret<false>(s, env, pc, 1);
        if (first.kind != StopKind::Limit) {
            return first;
        }
        s.c ^= 1;
        return interpret<false>(s, env, first.pc, limit);
    };
    CHECK(!difference(T("two", {movi(2, 1), movi(3, 1)}).xr(2, 1).xr(3, 1), broken).empty());
    CHECK(!difference(T("a branch", {movi(2, 1), bt(kCode + 2, kCode + 6), movi(3, 1)}).c(1).xr(2, 1), broken).empty());
}
