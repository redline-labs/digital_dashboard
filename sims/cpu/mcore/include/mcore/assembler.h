// The M·CORE's instructions as words, for programs written in C++: the tests', so that no target toolchain is needed in
// the tree. Each function is an instruction by the GNU assembler's name, with a byte displacement where that has one,
// and for what is relative to the pc the instruction's own address and the target's.
#pragma once

#include <cstdint>

namespace sim::mcore::encode {

constexpr uint16_t w(uint32_t v) { return uint16_t(v); }

constexpr uint16_t bkpt() { return 0x0000; }
constexpr uint16_t sync() { return 0x0001; }
constexpr uint16_t rte() { return 0x0002; }
constexpr uint16_t rfi() { return 0x0003; }
constexpr uint16_t stop() { return 0x0004; }
constexpr uint16_t wait() { return 0x0005; }
constexpr uint16_t doze() { return 0x0006; }
constexpr uint16_t idly4() { return 0x0007; }
constexpr uint16_t trap(unsigned n) { return w(0x0008 | n); }
constexpr uint16_t mvc(unsigned rx) { return w(0x0020 | rx); }
constexpr uint16_t mvcv(unsigned rx) { return w(0x0030 | rx); }
constexpr uint16_t ldq(unsigned ry) { return w(0x0040 | ry); }  // ldq r4-r7, (ry)
constexpr uint16_t stq(unsigned ry) { return w(0x0050 | ry); }
constexpr uint16_t ldm(unsigned rf) { return w(0x0060 | rf); }  // ldm rf-r15, (r0)
constexpr uint16_t stm(unsigned rf) { return w(0x0070 | rf); }
constexpr uint16_t dect(unsigned rx) { return w(0x0080 | rx); }
constexpr uint16_t decf(unsigned rx) { return w(0x0090 | rx); }
constexpr uint16_t inct(unsigned rx) { return w(0x00A0 | rx); }
constexpr uint16_t incf(unsigned rx) { return w(0x00B0 | rx); }
constexpr uint16_t jmp(unsigned rx) { return w(0x00C0 | rx); }
constexpr uint16_t jsr(unsigned rx) { return w(0x00D0 | rx); }
constexpr uint16_t ff1(unsigned rx) { return w(0x00E0 | rx); }
constexpr uint16_t brev(unsigned rx) { return w(0x00F0 | rx); }
constexpr uint16_t xtrb(unsigned n, unsigned ry) { return w(0x0100 | ((3 - n) << 4) | ry); }  // xtrbN r1, ry
constexpr uint16_t zextb(unsigned rx) { return w(0x0140 | rx); }
constexpr uint16_t sextb(unsigned rx) { return w(0x0150 | rx); }
constexpr uint16_t zexth(unsigned rx) { return w(0x0160 | rx); }
constexpr uint16_t sexth(unsigned rx) { return w(0x0170 | rx); }
constexpr uint16_t declt(unsigned rx) { return w(0x0180 | rx); }
constexpr uint16_t tstnbz(unsigned rx) { return w(0x0190 | rx); }
constexpr uint16_t decgt(unsigned rx) { return w(0x01A0 | rx); }
constexpr uint16_t decne(unsigned rx) { return w(0x01B0 | rx); }
constexpr uint16_t clrt(unsigned rx) { return w(0x01C0 | rx); }
constexpr uint16_t clrf(unsigned rx) { return w(0x01D0 | rx); }
constexpr uint16_t abs_(unsigned rx) { return w(0x01E0 | rx); }
constexpr uint16_t not_(unsigned rx) { return w(0x01F0 | rx); }
// two registers: op rx, ry
constexpr uint16_t rr(uint32_t top, unsigned rx, unsigned ry) { return w((top << 8) | (ry << 4) | rx); }
constexpr uint16_t movt(unsigned x, unsigned y) { return rr(0x02, x, y); }
constexpr uint16_t mult(unsigned x, unsigned y) { return rr(0x03, x, y); }
constexpr uint16_t subu(unsigned x, unsigned y) { return rr(0x05, x, y); }
constexpr uint16_t addc(unsigned x, unsigned y) { return rr(0x06, x, y); }
constexpr uint16_t subc(unsigned x, unsigned y) { return rr(0x07, x, y); }
constexpr uint16_t movf(unsigned x, unsigned y) { return rr(0x0A, x, y); }
constexpr uint16_t lsr(unsigned x, unsigned y) { return rr(0x0B, x, y); }
constexpr uint16_t cmphs(unsigned x, unsigned y) { return rr(0x0C, x, y); }
constexpr uint16_t cmplt(unsigned x, unsigned y) { return rr(0x0D, x, y); }
constexpr uint16_t tst(unsigned x, unsigned y) { return rr(0x0E, x, y); }
constexpr uint16_t cmpne(unsigned x, unsigned y) { return rr(0x0F, x, y); }
constexpr uint16_t mov(unsigned x, unsigned y) { return rr(0x12, x, y); }
constexpr uint16_t bgenr(unsigned x, unsigned y) { return rr(0x13, x, y); }
constexpr uint16_t rsub(unsigned x, unsigned y) { return rr(0x14, x, y); }
constexpr uint16_t ixw(unsigned x, unsigned y) { return rr(0x15, x, y); }
constexpr uint16_t and_(unsigned x, unsigned y) { return rr(0x16, x, y); }
constexpr uint16_t xor_(unsigned x, unsigned y) { return rr(0x17, x, y); }
constexpr uint16_t asr(unsigned x, unsigned y) { return rr(0x1A, x, y); }
constexpr uint16_t lsl(unsigned x, unsigned y) { return rr(0x1B, x, y); }
constexpr uint16_t addu(unsigned x, unsigned y) { return rr(0x1C, x, y); }
constexpr uint16_t ixh(unsigned x, unsigned y) { return rr(0x1D, x, y); }
constexpr uint16_t or_(unsigned x, unsigned y) { return rr(0x1E, x, y); }
constexpr uint16_t andn(unsigned x, unsigned y) { return rr(0x1F, x, y); }
constexpr uint16_t mulsh(unsigned x, unsigned y) { return rr(0x68, x, y); }
// control registers
constexpr uint16_t mfcr(unsigned rx, unsigned cr) { return w(0x1000 | (cr << 4) | rx); }
constexpr uint16_t mtcr(unsigned rx, unsigned cr) { return w(0x1800 | (cr << 4) | rx); }
// psrset/psrclr's field: the alternate register file (0) or the interrupt / fast-interrupt / exception enables
inline constexpr unsigned kAf = 0;
inline constexpr unsigned kIe = 1;
inline constexpr unsigned kFe = 2;
inline constexpr unsigned kEe = 4;
constexpr uint16_t psrclr(unsigned f) { return w(0x11F0 | f); }
constexpr uint16_t psrset(unsigned f) { return w(0x11F8 | f); }
// register, 5-bit immediate: (op7 << 9) | (imm5 << 4) | rx
constexpr uint16_t ri(uint32_t op7, unsigned rx, uint32_t i5) { return w((op7 << 9) | ((i5 & 31) << 4) | rx); }
constexpr uint16_t addi(unsigned x, uint32_t imm) { return ri(0x10, x, imm - 1); }  // imm 1..32
constexpr uint16_t cmplti(unsigned x, uint32_t imm) { return ri(0x11, x, imm - 1); }
constexpr uint16_t subi(unsigned x, uint32_t imm) { return ri(0x12, x, imm - 1); }
constexpr uint16_t rsubi(unsigned x, uint32_t imm) { return ri(0x14, x, imm); }  // imm 0..31
constexpr uint16_t cmpnei(unsigned x, uint32_t imm) { return ri(0x15, x, imm); }
constexpr uint16_t bmaski(unsigned x, uint32_t imm) { return ri(0x16, x, imm == 32 ? 0 : imm); }  // 8..32
constexpr uint16_t divu(unsigned x) { return ri(0x16, x, 1); }  // divu rx, r1
constexpr uint16_t andi(unsigned x, uint32_t imm) { return ri(0x17, x, imm); }
constexpr uint16_t bclri(unsigned x, uint32_t imm) { return ri(0x18, x, imm); }
constexpr uint16_t bgeni(unsigned x, uint32_t imm) { return ri(0x19, x, imm); }  // 7..31
constexpr uint16_t divs(unsigned x) { return ri(0x19, x, 1); }  // divs rx, r1
constexpr uint16_t bseti(unsigned x, uint32_t imm) { return ri(0x1A, x, imm); }
constexpr uint16_t btsti(unsigned x, uint32_t imm) { return ri(0x1B, x, imm); }
constexpr uint16_t rotli(unsigned x, uint32_t imm) { return ri(0x1C, x, imm); }  // 1..31
constexpr uint16_t xsr(unsigned x) { return ri(0x1C, x, 0); }
constexpr uint16_t asri(unsigned x, uint32_t imm) { return ri(0x1D, x, imm); }
constexpr uint16_t asrc(unsigned x) { return ri(0x1D, x, 0); }
constexpr uint16_t lsli(unsigned x, uint32_t imm) { return ri(0x1E, x, imm); }
constexpr uint16_t lslc(unsigned x) { return ri(0x1E, x, 0); }
constexpr uint16_t lsri(unsigned x, uint32_t imm) { return ri(0x1F, x, imm); }
constexpr uint16_t lsrc(unsigned x) { return ri(0x1F, x, 0); }
constexpr uint16_t movi(unsigned x, uint32_t imm) { return w(0x6000 | ((imm & 127) << 4) | x); }  // 0..127
// loads and stores: op rz, (rx, disp) with disp in bytes (scaled by the size)
constexpr uint16_t ls(uint32_t top4, unsigned rz, unsigned rx, uint32_t field) {
    return w((top4 << 12) | (rz << 8) | (field << 4) | rx);
}
constexpr uint16_t ld(unsigned rz, unsigned rx, uint32_t disp) { return ls(0x8, rz, rx, disp / 4); }
constexpr uint16_t st(unsigned rz, unsigned rx, uint32_t disp) { return ls(0x9, rz, rx, disp / 4); }
constexpr uint16_t ldb(unsigned rz, unsigned rx, uint32_t disp) { return ls(0xA, rz, rx, disp); }
constexpr uint16_t stb(unsigned rz, unsigned rx, uint32_t disp) { return ls(0xB, rz, rx, disp); }
constexpr uint16_t ldh(unsigned rz, unsigned rx, uint32_t disp) { return ls(0xC, rz, rx, disp / 2); }
constexpr uint16_t sth(unsigned rz, unsigned rx, uint32_t disp) { return ls(0xD, rz, rx, disp / 2); }
// PC-relative: the word at `at` reaching `target`
constexpr uint16_t b11(uint32_t top5, uint32_t at, uint32_t target) {
    const int32_t d = (int32_t(target) - int32_t(at + 2)) / 2;  // -1024..1023
    return w((top5 << 11) | (uint32_t(d) & 0x7FF));
}
constexpr uint16_t bt(uint32_t at, uint32_t t) { return b11(0x1C, at, t); }
constexpr uint16_t bf(uint32_t at, uint32_t t) { return b11(0x1D, at, t); }
constexpr uint16_t br(uint32_t at, uint32_t t) { return b11(0x1E, at, t); }
constexpr uint16_t bsr(uint32_t at, uint32_t t) { return b11(0x1F, at, t); }
constexpr uint16_t loopt(unsigned ry, uint32_t at, uint32_t t) {
    return w(0x0400 | (ry << 4) | ((16 - (at + 2 - t) / 2) & 15));
}
// lrw/jmpi/jsri with the literal at `lit` (a word; (at + 2 + 4 * d8) & ~3)
constexpr uint16_t l8(uint32_t top, uint32_t at, uint32_t lit) {
    return w((top << 8) | (((lit - ((at + 2) & ~3u)) / 4) & 0xFF));
}
constexpr uint16_t lrw(unsigned rz, uint32_t at, uint32_t lit) { return l8(0x70 | rz, at, lit); }
constexpr uint16_t jmpi(uint32_t at, uint32_t lit) { return l8(0x70, at, lit); }
constexpr uint16_t jsri(uint32_t at, uint32_t lit) { return l8(0x7F, at, lit); }

}  // namespace sim::mcore::encode
