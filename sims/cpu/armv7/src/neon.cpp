// Advanced SIMD data processing (armv7/neon.h). Every operation reads its operands whole before it writes, so a
// destination that overlaps a source (VZIP d0, d0; VMOVN d0, q0) sees the old values, as the pseudocode does.
#include "armv7/neon.h"

#include <array>
#include <bit>
#include <cstdint>

#include "armv7/fp.h"

namespace sim::armv7::neon {

namespace {

using i128 = __int128;

// Up to one Q register as bytes, with element access of 1, 2, 4 or 8 bytes.
struct Vec {
    std::array<uint64_t, 2> w{};

    uint64_t get(unsigned esize, unsigned i) const {
        const unsigned bits = 8 * esize;
        const unsigned bit = bits * i;
        const uint64_t word = w[bit / 64];
        return bits == 64 ? word : (word >> (bit % 64)) & ((uint64_t(1) << bits) - 1);
    }
    void set(unsigned esize, unsigned i, uint64_t v) {
        const unsigned bits = 8 * esize;
        const unsigned bit = bits * i;
        if (bits == 64) {
            w[bit / 64] = v;
            return;
        }
        const uint64_t mask = ((uint64_t(1) << bits) - 1) << (bit % 64);
        w[bit / 64] = (w[bit / 64] & ~mask) | ((v << (bit % 64)) & mask);
    }
};

Vec read(const CpuState& s, unsigned d, unsigned regs) {
    Vec v;
    v.w[0] = s.d[d & 31];
    if (regs == 2) {
        v.w[1] = s.d[(d + 1) & 31];
    }
    return v;
}

void write(CpuState& s, unsigned d, unsigned regs, const Vec& v) {
    s.d[d & 31] = v.w[0];
    if (regs == 2) {
        s.d[(d + 1) & 31] = v.w[1];
    }
}

int64_t sx(uint64_t v, unsigned esize) {
    const unsigned shift = 64 - 8 * esize;
    return std::bit_cast<int64_t>(v << shift) >> shift;
}

uint64_t ones(unsigned esize) {
    return esize == 8 ? ~uint64_t(0) : (uint64_t(1) << (8 * esize)) - 1;
}

// The element as a number: signed or unsigned.
i128 val(uint64_t v, unsigned esize, bool is_unsigned) {
    return is_unsigned ? i128(v) : i128(sx(v, esize));
}

struct Sat {
    CpuState& s;

    uint64_t sat(i128 v, unsigned esize, bool is_unsigned) {
        const unsigned bits = 8 * esize;
        i128 hi = 0;
        i128 lo = 0;
        if (is_unsigned) {
            hi = (i128(1) << bits) - 1;
            lo = 0;
        } else {
            hi = (i128(1) << (bits - 1)) - 1;
            lo = -(i128(1) << (bits - 1));
        }
        if (v > hi) {
            s.fpscr |= kFpscrQc;
            v = hi;
        } else if (v < lo) {
            s.fpscr |= kFpscrQc;
            v = lo;
        }
        return static_cast<uint64_t>(v) & ones(esize);
    }
};

uint64_t trunc(i128 v, unsigned esize) {
    return static_cast<uint64_t>(v) & ones(esize);
}

// A shift by a signed register amount (VSHL/VQSHL/VRSHL/VQRSHL): positive left, negative right.
i128 shift_signed(i128 v, int amount, bool round) {
    if (amount >= 0) {
        // An element is at most 64 bits, so 63 places still fit in 128; beyond, only the sign of a non-zero value
        // matters (it saturates, and the plain shift returns 0 for any amount >= the element size).
        if (amount >= 64) {
            return v == 0 ? 0 : (v > 0 ? (i128(1) << 100) : -(i128(1) << 100));
        }
        return v * (i128(1) << amount);
    }
    const int r = -amount;
    if (r >= 100) {
        return round ? 0 : (v < 0 ? -1 : 0);
    }
    const i128 rounding = round ? (i128(1) << (r - 1)) : 0;
    return (v + rounding) >> r;
}

uint64_t poly_mul(uint64_t a, uint64_t b, unsigned bits) {
    uint64_t r = 0;
    for (unsigned i = 0; i < bits; ++i) {
        if ((b >> i) & 1) {
            r ^= a << i;
        }
    }
    return r;
}

uint64_t abs_diff(i128 a, i128 b) {
    return static_cast<uint64_t>(a > b ? a - b : b - a);
}

unsigned count_leading_sign(uint64_t v, unsigned esize) {
    const unsigned bits = 8 * esize;
    const uint64_t top = (v >> (bits - 1)) & 1;
    unsigned n = 0;
    for (int i = int(bits) - 2; i >= 0; --i) {
        if (((v >> i) & 1) != top) {
            break;
        }
        ++n;
    }
    return n;
}

unsigned count_leading_zeros(uint64_t v, unsigned esize) {
    const unsigned bits = 8 * esize;
    unsigned n = 0;
    for (int i = int(bits) - 1; i >= 0 && ((v >> i) & 1) == 0; --i) {
        ++n;
    }
    return n;
}

// The operands of one lane: the raw elements of n, m and the destination, and n and m as numbers (signed or
// unsigned per the U bit).
struct Lane {
    uint64_t a, b, c;
    i128 x, y;
    unsigned es;
    uint64_t all;
    uint32_t fa() const { return static_cast<uint32_t>(a); }
    uint32_t fb() const { return static_cast<uint32_t>(b); }
    uint32_t fc() const { return static_cast<uint32_t>(c); }
};

struct Exec {
    CpuState& s;
    const Insn& in;
    Sat q{s};

    bool quad() const { return in.has(flag::kQuad); }
    unsigned regs() const { return quad() ? 2 : 1; }
    bool u() const { return in.has(flag::kUnsigned); }
    unsigned lanes(unsigned esize) const { return 8 * regs() / esize; }
    fp::Env fpe() { return fp::neon_env(&s.fpscr); }
    // The half-precision conversions use the standard value but keep the FPSCR's AHP bit.
    fp::Env fpe_ahp() {
        fp::Env e = fp::neon_env(&s.fpscr);
        e.mode |= s.fpscr & kFpscrAhp;
        return e;
    }

    // ---- drivers: each applies a lane function across the operation's shape

    // d[i] = f(n[i], m[i], d[i]), every operand D or Q: the three-same and the two-register-and-shift forms
    // (for the latter n is m and b is unused).
    template <class F>
    bool same(unsigned rn, F&& f) {
        const unsigned es = in.size;
        const Vec n = read(s, rn, regs()), m = read(s, in.rm, regs()), d = read(s, in.rd, regs());
        Vec r;
        for (unsigned i = 0; i < lanes(es); ++i) {
            const uint64_t a = n.get(es, i), b = m.get(es, i);
            r.set(es, i, f(Lane{a, b, d.get(es, i), val(a, es, u()), val(b, es, u()), es, ones(es)}));
        }
        write(s, in.rd, regs(), r);
        return true;
    }

    // 64 bits at a time (the bitwise operations, and the modified immediates with `imm`).
    template <class F>
    bool words(F&& f) {
        const Vec n = read(s, in.rn, regs()), m = read(s, in.rm, regs());
        Vec d = read(s, in.rd, regs());
        for (unsigned i = 0; i < regs(); ++i) {
            d.w[i] = f(n.w[i], m.w[i], d.w[i]);
        }
        write(s, in.rd, regs(), d);
        return true;
    }

    // Pairwise (D only): the adjacent pairs of n, then of m.
    template <class F>
    bool pairwise(F&& f) {
        const unsigned es = in.size;
        const Vec n = read(s, in.rn, 1), m = read(s, in.rm, 1);
        const unsigned half = 4 / es;
        Vec r;
        for (unsigned i = 0; i < 2 * half; ++i) {
            const Vec& src = i < half ? n : m;
            const unsigned j = 2 * (i % half);
            const uint64_t a = src.get(es, j), b = src.get(es, j + 1);
            r.set(es, i, f(Lane{a, b, 0, val(a, es, u()), val(b, es, u()), es, ones(es)}));
        }
        write(s, in.rd, 1, r);
        return true;
    }

    // Long: d (Q, 2*size) = f(n (D, or Q with `wide_n`), m (D), d). x, y are n, m as numbers; c the old d lane.
    template <class F>
    bool lengthen(bool wide_n, F&& f) {
        const unsigned es = in.size, wide = 2 * es;
        const Vec n = read(s, in.rn, wide_n ? 2 : 1), m = read(s, in.rm, 1), d = read(s, in.rd, 2);
        Vec r;
        for (unsigned i = 0; i < 8 / es; ++i) {
            const uint64_t a = wide_n ? n.get(wide, i) : n.get(es, i), b = m.get(es, i);
            const i128 x = wide_n ? val(a, wide, u()) : val(a, es, u());
            r.set(wide, i, f(Lane{a, b, d.get(wide, i), x, val(b, es, u()), es, ones(wide)}));
        }
        write(s, in.rd, 2, r);
        return true;
    }

    // The high halves of n +/- m (both Q), into d (D).
    bool high_half(bool subtract, bool round) {
        const unsigned es = in.size, wide = 2 * es;
        const Vec n = read(s, in.rn, 2), m = read(s, in.rm, 2);
        Vec r;
        for (unsigned i = 0; i < 8 / es; ++i) {
            const i128 a = n.get(wide, i), b = m.get(wide, i);
            i128 v = subtract ? a - b : a + b;
            if (round) {
                v += i128(1) << (8 * es - 1);
            }
            r.set(es, i, trunc(v >> (8 * es), es));
        }
        write(s, in.rd, 1, r);
        return true;
    }

    // By a scalar: d = f(n, scalar, d), D or Q.
    template <class F>
    bool by_scalar(F&& f) {
        const unsigned es = in.size;
        const uint64_t sc = Vec{{s.d[in.rm & 31], 0}}.get(es, in.imm);
        const Vec n = read(s, in.rn, regs()), d = read(s, in.rd, regs());
        Vec r;
        for (unsigned i = 0; i < lanes(es); ++i) {
            const uint64_t a = n.get(es, i);
            r.set(es, i, f(Lane{a, sc, d.get(es, i), sx(a, es), sx(sc, es), es, ones(es)}));
        }
        write(s, in.rd, regs(), r);
        return true;
    }

    // Long by a scalar: d (Q) = f(n (D), scalar, d).
    template <class F>
    bool by_scalar_long(F&& f) {
        const unsigned es = in.size, wide = 2 * es;
        const uint64_t sc = Vec{{s.d[in.rm & 31], 0}}.get(es, in.imm);
        const Vec n = read(s, in.rn, 1), d = read(s, in.rd, 2);
        Vec r;
        for (unsigned i = 0; i < 8 / es; ++i) {
            const uint64_t a = n.get(es, i);
            r.set(wide, i, f(Lane{a, sc, d.get(wide, i), val(a, es, u()), val(sc, es, u()), es, ones(wide)}));
        }
        write(s, in.rd, 2, r);
        return true;
    }

    // Narrowing: d (D, size) = f(m's 2*size element), m Q.
    template <class F>
    bool narrow(F&& f) {
        const unsigned es = in.size;
        const Vec m = read(s, in.rm, 2);
        Vec r;
        for (unsigned i = 0; i < 8 / es; ++i) {
            r.set(es, i, f(m.get(2 * es, i)));
        }
        write(s, in.rd, 1, r);
        return true;
    }

    // Shift right and narrow: `sign_src` reads m's elements as signed, `round` rounds, then `out` saturates or
    // truncates.
    template <class F>
    bool shift_narrow(bool sign_src, bool round, F&& out) {
        const unsigned es = in.size, sh = in.imm2;
        return narrow([&](uint64_t raw) {
            const i128 x = sign_src ? i128(sx(raw, 2 * es)) : i128(raw);
            return out((x + (round ? (i128(1) << (sh - 1)) : 0)) >> sh);
        });
    }

    // Widening: d (Q, 2*size) = f(m (D, size)).
    template <class F>
    bool widen(F&& f) {
        const unsigned es = in.size;
        const Vec m = read(s, in.rm, 1);
        Vec r;
        for (unsigned i = 0; i < 8 / es; ++i) {
            r.set(2 * es, i, f(m.get(es, i)));
        }
        write(s, in.rd, 2, r);
        return true;
    }

    // One operand: d = f(m), D or Q (x is m signed).
    template <class F>
    bool unary(F&& f) {
        const unsigned es = in.size;
        const Vec m = read(s, in.rm, regs());
        Vec r;
        for (unsigned i = 0; i < lanes(es); ++i) {
            const uint64_t a = m.get(es, i);
            r.set(es, i, f(Lane{a, 0, 0, sx(a, es), 0, es, ones(es)}));
        }
        write(s, in.rd, regs(), r);
        return true;
    }

    bool shift_signed_op(bool round, bool saturate) {
        // VSHL Dd, Dm, Dn: the value is m and the count n's low byte (the operands are the other way round from
        // every other three-same operation).
        return same(in.rn, [&](const Lane& l) -> uint64_t {
            const int amount = static_cast<int8_t>(static_cast<uint8_t>(l.a & 0xFF));
            const i128 r = shift_signed(l.y, amount, round);
            if (saturate) {
                return q.sat(r, l.es, u());
            }
            return amount >= int(8 * l.es) ? 0 : trunc(r, l.es);
        });
    }

    bool doubling_high(bool round, uint64_t a, uint64_t b, unsigned es, uint64_t* out) {
        const unsigned bits = 8 * es;
        const i128 r = round ? (i128(1) << (bits - 1)) : 0;
        *out = q.sat((2 * i128(sx(a, es)) * sx(b, es) + r) >> bits, es, false);
        return true;
    }

    bool rev(unsigned group) {
        const unsigned es = in.size;
        if (es >= group) {
            return false;
        }
        const Vec m = read(s, in.rm, regs());
        Vec r;
        const unsigned per = group / es;
        for (unsigned i = 0; i < lanes(es); ++i) {
            r.set(es, i, m.get(es, i - i % per + (per - 1 - i % per)));
        }
        write(s, in.rd, regs(), r);
        return true;
    }

    bool pairwise_long(bool accumulate) {
        const unsigned es = in.size, wide = 2 * es;
        const Vec m = read(s, in.rm, regs()), d = read(s, in.rd, regs());
        Vec r;
        for (unsigned i = 0; i < lanes(wide); ++i) {
            i128 v = val(m.get(es, 2 * i), es, u()) + val(m.get(es, 2 * i + 1), es, u());
            if (accumulate) {
                v += i128(d.get(wide, i));
            }
            r.set(wide, i, trunc(v, wide));
        }
        write(s, in.rd, regs(), r);
        return true;
    }

    // VTRN, VUZP, VZIP: both registers are written.
    enum class Permute : uint8_t { Trn, Uzp, Zip };
    bool permute(Permute kind) {
        const unsigned es = in.size, n = lanes(es);
        const Vec d = read(s, in.rd, regs()), m = read(s, in.rm, regs());
        Vec rd = d, rm = m;
        switch (kind) {
            case Permute::Trn:
                for (unsigned i = 0; i + 1 < n; i += 2) {
                    rd.set(es, i + 1, m.get(es, i));
                    rm.set(es, i, d.get(es, i + 1));
                }
                break;
            case Permute::Uzp:
            case Permute::Zip: {
                std::array<uint64_t, 32> all{};
                std::array<uint64_t, 32> out{};
                for (unsigned i = 0; i < n; ++i) {
                    all[i] = d.get(es, i);
                    all[n + i] = m.get(es, i);
                }
                for (unsigned i = 0; i < n; ++i) {
                    if (kind == Permute::Zip) {
                        out[2 * i] = all[i];
                        out[2 * i + 1] = all[n + i];
                    } else {
                        out[i] = all[2 * i];
                        out[n + i] = all[2 * i + 1];
                    }
                }
                for (unsigned i = 0; i < n; ++i) {
                    rd.set(es, i, out[i]);
                    rm.set(es, i, out[n + i]);
                }
                break;
            }
        }
        write(s, in.rd, regs(), rd);
        write(s, in.rm, regs(), rm);
        return true;
    }

    bool ext() {
        const unsigned bytes = 8 * regs();
        const Vec n = read(s, in.rn, regs()), m = read(s, in.rm, regs());
        Vec r;
        for (unsigned i = 0; i < bytes; ++i) {
            const unsigned j = i + in.imm;
            r.set(1, i, j < bytes ? n.get(1, j) : m.get(1, j - bytes));
        }
        write(s, in.rd, regs(), r);
        return true;
    }

    bool table(bool extend) {
        const Vec idx = read(s, in.rm, 1), d = read(s, in.rd, 1);
        Vec r;
        for (unsigned i = 0; i < 8; ++i) {
            const uint64_t k = idx.get(1, i);
            uint64_t v = extend ? d.get(1, i) : 0;
            if (k < 8u * in.imm) {
                v = (s.d[(in.rn + k / 8) & 31] >> (8 * (k % 8))) & 0xFF;
            }
            r.set(1, i, v);
        }
        write(s, in.rd, 1, r);
        return true;
    }

    bool dup_scalar() {
        const uint64_t v = Vec{{s.d[in.rm & 31], 0}}.get(in.size, in.imm);
        Vec r;
        for (unsigned i = 0; i < lanes(in.size); ++i) {
            r.set(in.size, i, v);
        }
        write(s, in.rd, regs(), r);
        return true;
    }

    bool run() {
        const uint64_t imm64 = (uint64_t(in.imm2) << 32) | in.imm;
        const unsigned sh = in.imm2;
        const bool un = u();
        auto fe = [this] { return fpe(); };
        auto mask = [](bool b, const Lane& l) { return b ? l.all : uint64_t(0); };
        auto rnd = [sh](i128 x) { return (x + (i128(1) << (sh - 1))) >> sh; };
        switch (static_cast<NeonOp>(in.sub)) {
            // ---- three registers of the same length
            case NeonOp::Vhadd: return same(in.rn, [](const Lane& l) { return trunc((l.x + l.y) >> 1, l.es); });
            case NeonOp::Vrhadd: return same(in.rn, [](const Lane& l) { return trunc((l.x + l.y + 1) >> 1, l.es); });
            case NeonOp::Vhsub: return same(in.rn, [](const Lane& l) { return trunc((l.x - l.y) >> 1, l.es); });
            case NeonOp::Vqadd: return same(in.rn, [&](const Lane& l) { return q.sat(l.x + l.y, l.es, un); });
            case NeonOp::Vqsub: return same(in.rn, [&](const Lane& l) { return q.sat(l.x - l.y, l.es, un); });
            case NeonOp::Vand: return words([](uint64_t a, uint64_t b, uint64_t) { return a & b; });
            case NeonOp::Vbic: return words([](uint64_t a, uint64_t b, uint64_t) { return a & ~b; });
            case NeonOp::Vorr: return words([](uint64_t a, uint64_t b, uint64_t) { return a | b; });
            case NeonOp::Vorn: return words([](uint64_t a, uint64_t b, uint64_t) { return a | ~b; });
            case NeonOp::Veor: return words([](uint64_t a, uint64_t b, uint64_t) { return a ^ b; });
            case NeonOp::Vbsl: return words([](uint64_t a, uint64_t b, uint64_t c) { return (c & a) | (~c & b); });
            case NeonOp::Vbit: return words([](uint64_t a, uint64_t b, uint64_t c) { return (a & b) | (c & ~b); });
            case NeonOp::Vbif: return words([](uint64_t a, uint64_t b, uint64_t c) { return (c & b) | (a & ~b); });
            case NeonOp::Vcgt: return same(in.rn, [&](const Lane& l) { return mask(l.x > l.y, l); });
            case NeonOp::Vcge: return same(in.rn, [&](const Lane& l) { return mask(l.x >= l.y, l); });
            case NeonOp::Vshl: return shift_signed_op(false, false);
            case NeonOp::Vqshl: return shift_signed_op(false, true);
            case NeonOp::Vrshl: return shift_signed_op(true, false);
            case NeonOp::Vqrshl: return shift_signed_op(true, true);
            case NeonOp::Vmax: return same(in.rn, [](const Lane& l) { return l.x >= l.y ? l.a : l.b; });
            case NeonOp::Vmin: return same(in.rn, [](const Lane& l) { return l.x >= l.y ? l.b : l.a; });
            case NeonOp::Vabd: return same(in.rn, [](const Lane& l) { return trunc(i128(abs_diff(l.x, l.y)), l.es); });
            case NeonOp::Vaba:
                return same(in.rn, [](const Lane& l) { return trunc(i128(l.c) + i128(abs_diff(l.x, l.y)), l.es); });
            case NeonOp::Vadd: return same(in.rn, [](const Lane& l) { return trunc(i128(l.a) + i128(l.b), l.es); });
            case NeonOp::Vsub: return same(in.rn, [](const Lane& l) { return trunc(i128(l.a) - i128(l.b), l.es); });
            case NeonOp::Vtst: return same(in.rn, [&](const Lane& l) { return mask((l.a & l.b) != 0, l); });
            case NeonOp::Vceq: return same(in.rn, [&](const Lane& l) { return mask(l.a == l.b, l); });
            case NeonOp::Vmla:
                return same(in.rn, [](const Lane& l) { return trunc(i128(l.c) + i128(l.a) * i128(l.b), l.es); });
            case NeonOp::Vmls:
                return same(in.rn, [](const Lane& l) { return trunc(i128(l.c) - i128(l.a) * i128(l.b), l.es); });
            case NeonOp::Vmul: return same(in.rn, [](const Lane& l) { return trunc(i128(l.a) * i128(l.b), l.es); });
            case NeonOp::Vmulp: return same(in.rn, [](const Lane& l) { return poly_mul(l.a, l.b, 8) & 0xFF; });
            case NeonOp::Vpmax: return pairwise([](const Lane& l) { return l.x >= l.y ? l.a : l.b; });
            case NeonOp::Vpmin: return pairwise([](const Lane& l) { return l.x >= l.y ? l.b : l.a; });
            case NeonOp::Vpadd: return pairwise([](const Lane& l) { return trunc(i128(l.a) + i128(l.b), l.es); });
            case NeonOp::Vqdmulh:
            case NeonOp::Vqrdmulh: {
                const bool round = static_cast<NeonOp>(in.sub) == NeonOp::Vqrdmulh;
                return same(in.rn, [&](const Lane& l) {
                    uint64_t v = 0;
                    doubling_high(round, l.a, l.b, l.es, &v);
                    return v;
                });
            }
            case NeonOp::VaddF: return same(in.rn, [&](const Lane& l) { return uint64_t(fp::add32(fe(), l.fa(), l.fb())); });
            case NeonOp::VsubF: return same(in.rn, [&](const Lane& l) { return uint64_t(fp::sub32(fe(), l.fa(), l.fb())); });
            case NeonOp::VpaddF: return pairwise([&](const Lane& l) { return uint64_t(fp::add32(fe(), l.fa(), l.fb())); });
            case NeonOp::VabdF:
                return same(in.rn, [&](const Lane& l) { return uint64_t(fp::sub32(fe(), l.fa(), l.fb()) & 0x7FFFFFFFu); });
            case NeonOp::VmlaF:
                return same(in.rn, [&](const Lane& l) {
                    return uint64_t(fp::add32(fe(), l.fc(), fp::mul32(fe(), l.fa(), l.fb())));
                });
            case NeonOp::VmlsF:
                return same(in.rn, [&](const Lane& l) {
                    return uint64_t(fp::add32(fe(), l.fc(), fp::mul32(fe(), l.fa(), l.fb()) ^ 0x80000000u));
                });
            case NeonOp::VmulF: return same(in.rn, [&](const Lane& l) { return uint64_t(fp::mul32(fe(), l.fa(), l.fb())); });
            case NeonOp::VceqF: return same(in.rn, [&](const Lane& l) { return mask(fp::eq32(fe(), l.fa(), l.fb()), l); });
            case NeonOp::VcgeF: return same(in.rn, [&](const Lane& l) { return mask(fp::ge32(fe(), l.fa(), l.fb()), l); });
            case NeonOp::VcgtF: return same(in.rn, [&](const Lane& l) { return mask(fp::gt32(fe(), l.fa(), l.fb()), l); });
            case NeonOp::VacgeF:
                return same(in.rn, [&](const Lane& l) {
                    return mask(fp::ge32(fe(), l.fa() & 0x7FFFFFFFu, l.fb() & 0x7FFFFFFFu), l);
                });
            case NeonOp::VacgtF:
                return same(in.rn, [&](const Lane& l) {
                    return mask(fp::gt32(fe(), l.fa() & 0x7FFFFFFFu, l.fb() & 0x7FFFFFFFu), l);
                });
            case NeonOp::VmaxF: return same(in.rn, [&](const Lane& l) { return uint64_t(fp::max32(fe(), l.fa(), l.fb())); });
            case NeonOp::VminF: return same(in.rn, [&](const Lane& l) { return uint64_t(fp::min32(fe(), l.fa(), l.fb())); });
            case NeonOp::VpmaxF: return pairwise([&](const Lane& l) { return uint64_t(fp::max32(fe(), l.fa(), l.fb())); });
            case NeonOp::VpminF: return pairwise([&](const Lane& l) { return uint64_t(fp::min32(fe(), l.fa(), l.fb())); });
            case NeonOp::VrecpsF:
                return same(in.rn, [&](const Lane& l) { return uint64_t(fp::recip_step32(fe(), l.fa(), l.fb())); });
            case NeonOp::VrsqrtsF:
                return same(in.rn, [&](const Lane& l) { return uint64_t(fp::rsqrt_step32(fe(), l.fa(), l.fb())); });

            // ---- three registers of different lengths
            case NeonOp::Vaddl: return lengthen(false, [](const Lane& l) { return trunc(l.x + l.y, 2 * l.es); });
            case NeonOp::Vaddw: return lengthen(true, [](const Lane& l) { return trunc(l.x + l.y, 2 * l.es); });
            case NeonOp::Vsubl: return lengthen(false, [](const Lane& l) { return trunc(l.x - l.y, 2 * l.es); });
            case NeonOp::Vsubw: return lengthen(true, [](const Lane& l) { return trunc(l.x - l.y, 2 * l.es); });
            case NeonOp::Vaddhn: return high_half(false, false);
            case NeonOp::Vraddhn: return high_half(false, true);
            case NeonOp::Vsubhn: return high_half(true, false);
            case NeonOp::Vrsubhn: return high_half(true, true);
            case NeonOp::Vabal:
                return lengthen(false, [](const Lane& l) { return trunc(i128(l.c) + i128(abs_diff(l.x, l.y)), 2 * l.es); });
            case NeonOp::Vabdl: return lengthen(false, [](const Lane& l) { return abs_diff(l.x, l.y); });
            case NeonOp::Vmlal: return lengthen(false, [](const Lane& l) { return trunc(i128(l.c) + l.x * l.y, 2 * l.es); });
            case NeonOp::Vmlsl: return lengthen(false, [](const Lane& l) { return trunc(i128(l.c) - l.x * l.y, 2 * l.es); });
            case NeonOp::Vmull: return lengthen(false, [](const Lane& l) { return trunc(l.x * l.y, 2 * l.es); });
            case NeonOp::Vmullp: return lengthen(false, [](const Lane& l) { return poly_mul(l.a, l.b, 8) & 0xFFFF; });
            case NeonOp::Vqdmull:
                return lengthen(false, [&](const Lane& l) { return q.sat(2 * l.x * l.y, 2 * l.es, false); });
            case NeonOp::Vqdmlal:
            case NeonOp::Vqdmlsl: {
                const bool add = static_cast<NeonOp>(in.sub) == NeonOp::Vqdmlal;
                return lengthen(false, [&](const Lane& l) {
                    const unsigned wide = 2 * l.es;
                    const i128 prod = sx(q.sat(2 * l.x * l.y, wide, false), wide);
                    const i128 old = sx(l.c, wide);
                    return q.sat(add ? old + prod : old - prod, wide, false);
                });
            }

            // ---- two registers and a scalar
            case NeonOp::VmlaS: return by_scalar([](const Lane& l) { return trunc(i128(l.c) + i128(l.a) * i128(l.b), l.es); });
            case NeonOp::VmlsS: return by_scalar([](const Lane& l) { return trunc(i128(l.c) - i128(l.a) * i128(l.b), l.es); });
            case NeonOp::VmulS: return by_scalar([](const Lane& l) { return trunc(i128(l.a) * i128(l.b), l.es); });
            case NeonOp::VqdmulhS:
            case NeonOp::VqrdmulhS: {
                const bool round = static_cast<NeonOp>(in.sub) == NeonOp::VqrdmulhS;
                return by_scalar([&](const Lane& l) {
                    uint64_t v = 0;
                    doubling_high(round, l.a, l.b, l.es, &v);
                    return v;
                });
            }
            case NeonOp::VmlaSF:
                return by_scalar([&](const Lane& l) {
                    return uint64_t(fp::add32(fe(), l.fc(), fp::mul32(fe(), l.fa(), l.fb())));
                });
            case NeonOp::VmlsSF:
                return by_scalar([&](const Lane& l) {
                    return uint64_t(fp::add32(fe(), l.fc(), fp::mul32(fe(), l.fa(), l.fb()) ^ 0x80000000u));
                });
            case NeonOp::VmulSF: return by_scalar([&](const Lane& l) { return uint64_t(fp::mul32(fe(), l.fa(), l.fb())); });
            case NeonOp::VmlalS: return by_scalar_long([](const Lane& l) { return trunc(i128(l.c) + l.x * l.y, 2 * l.es); });
            case NeonOp::VmlslS: return by_scalar_long([](const Lane& l) { return trunc(i128(l.c) - l.x * l.y, 2 * l.es); });
            case NeonOp::VmullS: return by_scalar_long([](const Lane& l) { return trunc(l.x * l.y, 2 * l.es); });
            case NeonOp::VqdmullS:
                return by_scalar_long([&](const Lane& l) { return q.sat(2 * l.x * l.y, 2 * l.es, false); });
            case NeonOp::VqdmlalS:
            case NeonOp::VqdmlslS: {
                const bool add = static_cast<NeonOp>(in.sub) == NeonOp::VqdmlalS;
                return by_scalar_long([&](const Lane& l) {
                    const unsigned wide = 2 * l.es;
                    const i128 prod = sx(q.sat(2 * l.x * l.y, wide, false), wide);
                    const i128 old = sx(l.c, wide);
                    return q.sat(add ? old + prod : old - prod, wide, false);
                });
            }

            // ---- two registers and a shift amount (same() with n = m: a and x are the source element)
            case NeonOp::Vshr: return same(in.rm, [&](const Lane& l) { return trunc(l.x >> sh, l.es); });
            case NeonOp::Vsra: return same(in.rm, [&](const Lane& l) { return trunc(i128(l.c) + (l.x >> sh), l.es); });
            case NeonOp::Vrshr: return same(in.rm, [&](const Lane& l) { return trunc(rnd(l.x), l.es); });
            case NeonOp::Vrsra: return same(in.rm, [&](const Lane& l) { return trunc(i128(l.c) + rnd(l.x), l.es); });
            case NeonOp::Vsri:
                return same(in.rm, [&](const Lane& l) {
                    const bool all_out = sh >= 8 * l.es;
                    const uint64_t m = all_out ? 0 : l.all >> sh;
                    return (l.c & ~m & l.all) | ((all_out ? 0 : l.a >> sh) & m);
                });
            case NeonOp::VshlI: return same(in.rm, [&](const Lane& l) { return trunc(i128(l.a) << sh, l.es); });
            case NeonOp::Vsli:
                return same(in.rm, [&](const Lane& l) {
                    const uint64_t m = (l.all << sh) & l.all;
                    return (l.c & ~m & l.all) | ((l.a << sh) & m);
                });
            case NeonOp::Vqshlu: return same(in.rm, [&](const Lane& l) { return q.sat(i128(sx(l.a, l.es)) << sh, l.es, true); });
            case NeonOp::VqshlI: return same(in.rm, [&](const Lane& l) { return q.sat(l.x << sh, l.es, un); });
            case NeonOp::Vshrn: return shift_narrow(false, false, [&](i128 v) { return trunc(v, in.size); });
            case NeonOp::Vrshrn: return shift_narrow(false, true, [&](i128 v) { return trunc(v, in.size); });
            case NeonOp::Vqshrn: return shift_narrow(!un, false, [&](i128 v) { return q.sat(v, in.size, un); });
            case NeonOp::Vqrshrn: return shift_narrow(!un, true, [&](i128 v) { return q.sat(v, in.size, un); });
            case NeonOp::Vqshrun: return shift_narrow(true, false, [&](i128 v) { return q.sat(v, in.size, true); });
            case NeonOp::Vqrshrun: return shift_narrow(true, true, [&](i128 v) { return q.sat(v, in.size, true); });
            case NeonOp::Vshll: return widen([&](uint64_t a) { return trunc(val(a, in.size, un) << sh, 2 * in.size); });
            case NeonOp::VcvtFixedToF:
                return same(in.rm, [&](const Lane& l) { return uint64_t(fp::fixed_to_f32(fe(), l.fa(), sh, 32, un)); });
            case NeonOp::VcvtFToFixed:
                return same(in.rm, [&](const Lane& l) { return uint64_t(fp::f32_to_fixed(fe(), l.fa(), sh, 32, un, true)); });

            // ---- two registers, miscellaneous
            case NeonOp::Vrev64: return rev(8);
            case NeonOp::Vrev32: return rev(4);
            case NeonOp::Vrev16: return rev(2);
            case NeonOp::Vpaddl: return pairwise_long(false);
            case NeonOp::Vpadal: return pairwise_long(true);
            case NeonOp::Vcls: return unary([](const Lane& l) { return uint64_t(count_leading_sign(l.a, l.es)); });
            case NeonOp::Vclz: return unary([](const Lane& l) { return uint64_t(count_leading_zeros(l.a, l.es)); });
            case NeonOp::Vcnt: return unary([](const Lane& l) { return uint64_t(std::popcount(l.a)); });
            case NeonOp::Vmvn: return unary([](const Lane& l) { return ~l.a & l.all; });
            case NeonOp::Vqabs: return unary([&](const Lane& l) { return q.sat(l.x < 0 ? -l.x : l.x, l.es, false); });
            case NeonOp::Vqneg: return unary([&](const Lane& l) { return q.sat(-l.x, l.es, false); });
            case NeonOp::Vcgt0: return unary([&](const Lane& l) { return mask(l.x > 0, l); });
            case NeonOp::Vcge0: return unary([&](const Lane& l) { return mask(l.x >= 0, l); });
            case NeonOp::Vceq0: return unary([&](const Lane& l) { return mask(l.x == 0, l); });
            case NeonOp::Vcle0: return unary([&](const Lane& l) { return mask(l.x <= 0, l); });
            case NeonOp::Vclt0: return unary([&](const Lane& l) { return mask(l.x < 0, l); });
            case NeonOp::Vabs: return unary([](const Lane& l) { return trunc(l.x < 0 ? -l.x : l.x, l.es); });
            case NeonOp::Vneg: return unary([](const Lane& l) { return trunc(-l.x, l.es); });
            case NeonOp::Vcgt0F: return unary([&](const Lane& l) { return mask(fp::gt32(fe(), l.fa(), 0), l); });
            case NeonOp::Vcge0F: return unary([&](const Lane& l) { return mask(fp::ge32(fe(), l.fa(), 0), l); });
            case NeonOp::Vceq0F: return unary([&](const Lane& l) { return mask(fp::eq32(fe(), l.fa(), 0), l); });
            case NeonOp::Vcle0F: return unary([&](const Lane& l) { return mask(fp::ge32(fe(), 0, l.fa()), l); });
            case NeonOp::Vclt0F: return unary([&](const Lane& l) { return mask(fp::gt32(fe(), 0, l.fa()), l); });
            case NeonOp::VabsF: return unary([](const Lane& l) { return uint64_t(l.fa() & 0x7FFFFFFFu); });
            case NeonOp::VnegF: return unary([](const Lane& l) { return uint64_t(l.fa() ^ 0x80000000u); });
            case NeonOp::Vswp: {
                const Vec d = read(s, in.rd, regs()), m = read(s, in.rm, regs());
                write(s, in.rd, regs(), m);
                write(s, in.rm, regs(), d);
                return true;
            }
            case NeonOp::Vtrn: return permute(Permute::Trn);
            case NeonOp::Vuzp: return permute(Permute::Uzp);
            case NeonOp::Vzip: return permute(Permute::Zip);
            case NeonOp::Vmovn: return narrow([&](uint64_t raw) { return raw & ones(in.size); });
            case NeonOp::Vqmovun: return narrow([&](uint64_t raw) { return q.sat(sx(raw, 2 * in.size), in.size, true); });
            case NeonOp::Vqmovn:
                return narrow([&](uint64_t raw) { return q.sat(val(raw, 2 * in.size, un), in.size, un); });
            case NeonOp::VshllMax: return widen([&](uint64_t a) { return trunc(i128(a) << (8 * in.size), 2 * in.size); });
            case NeonOp::VcvtF32ToF16: {
                const Vec m = read(s, in.rm, 2);
                Vec r;
                for (unsigned i = 0; i < 4; ++i) {
                    r.set(2, i, fp::f32_to_f16(fpe_ahp(), static_cast<uint32_t>(m.get(4, i))));
                }
                write(s, in.rd, 1, r);
                return true;
            }
            case NeonOp::VcvtF16ToF32: {
                const Vec m = read(s, in.rm, 1);
                Vec r;
                for (unsigned i = 0; i < 4; ++i) {
                    r.set(4, i, fp::f16_to_f32(fpe_ahp(), static_cast<uint16_t>(m.get(2, i))));
                }
                write(s, in.rd, 2, r);
                return true;
            }
            case NeonOp::Vrecpe: return unary([](const Lane& l) { return uint64_t(fp::recip_estimate_u32(l.fa())); });
            case NeonOp::Vrsqrte: return unary([](const Lane& l) { return uint64_t(fp::rsqrt_estimate_u32(l.fa())); });
            case NeonOp::VrecpeF: return unary([&](const Lane& l) { return uint64_t(fp::recip_estimate32(fe(), l.fa())); });
            case NeonOp::VrsqrteF: return unary([&](const Lane& l) { return uint64_t(fp::rsqrt_estimate32(fe(), l.fa())); });
            case NeonOp::VcvtFToS: return unary([&](const Lane& l) { return uint64_t(fp::f32_to_fixed(fe(), l.fa(), 0, 32, false, true)); });
            case NeonOp::VcvtFToU: return unary([&](const Lane& l) { return uint64_t(fp::f32_to_fixed(fe(), l.fa(), 0, 32, true, true)); });
            case NeonOp::VcvtSToF: return unary([&](const Lane& l) { return uint64_t(fp::fixed_to_f32(fe(), l.fa(), 0, 32, false)); });
            case NeonOp::VcvtUToF: return unary([&](const Lane& l) { return uint64_t(fp::fixed_to_f32(fe(), l.fa(), 0, 32, true)); });

            // ---- one register and a modified immediate
            case NeonOp::VmovI: return words([&](uint64_t, uint64_t, uint64_t) { return imm64; });
            case NeonOp::VmvnI: return words([&](uint64_t, uint64_t, uint64_t) { return ~imm64; });
            case NeonOp::VorrI: return words([&](uint64_t, uint64_t, uint64_t c) { return c | imm64; });
            case NeonOp::VbicI: return words([&](uint64_t, uint64_t, uint64_t c) { return c & ~imm64; });

            // ---- the rest
            case NeonOp::Vext: return ext();
            case NeonOp::Vtbl: return table(false);
            case NeonOp::Vtbx: return table(true);
            case NeonOp::VdupScalar: return dup_scalar();
            case NeonOp::VdupCore:  // cpu.h passes the core register to dup_core()
            case NeonOp::Vld:
            case NeonOp::Vst:
            case NeonOp::Count_:
                return false;
        }
        return false;
    }
};

}  // namespace

bool execute(CpuState& s, const Insn& in) {
    Exec x{s, in};
    return x.run();
}

void dup_core(CpuState& s, const Insn& in, uint32_t value) {
    const unsigned regs = in.has(flag::kQuad) ? 2 : 1;
    Vec r;
    for (unsigned i = 0; i < 8 * regs / in.size; ++i) {
        r.set(in.size, i, value);
    }
    write(s, in.rn, regs, r);
}

}  // namespace sim::armv7::neon
