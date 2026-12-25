// armv7_engine_diff: random two-core programs on the interpreter and on another engine, compared at random times.
//
//   armv7_engine_diff --engine block|jit|broken [--cases N] [--seed S]
//
// Each case fills two code pages with random words (ARM or Thumb, per core) that decode to something other than WFI
// or a CP15/CPSR write -- integer, VFP, Advanced SIMD, loads and stores, exclusives, branches, SVC, WFE/SEV -- and
// starts both cores from random registers, half of them pointing into the RAM the code is in, so stores land in code
// (exercising the dropping of decoded code) and in the other core's data. Half the cases are floating point: half
// their instructions VFP, the D registers edge values (NaNs, infinities, denormals), and the FPSCR's mode and the
// VFP's enable not always the defaults, which the JIT's native VFP depends on. Exceptions return: an undefined
// instruction or an SVC to the next instruction, a data abort past the access, a prefetch abort to the start
// of the core's code.
// Both machines run to the same sequence of random times (with a random slice length, so the cores interleave at
// different points), and every register of both cores, their cycle counts, all of RAM and the host's
// floating-point mode are compared after each.
// `broken` flips one register bit part-way through on the second machine: the checker must catch it (the test
// expects a failure), or a checker that cannot fail would prove nothing.
#if defined(__x86_64__)
#include <xmmintrin.h>
#endif

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "armv7/cpu.h"
#include "armv7/isa.h"
#include "armv7/machine.h"

using namespace sim::armv7;

namespace {

constexpr uint32_t kRamSize = 0x00100000;
constexpr uint32_t kVectors = 0x00008000;
constexpr uint32_t kCode[2] = {0x00010000, 0x00020000};
constexpr uint32_t kCodeSize = 0x1000;

// The exception vectors, each a one-instruction handler.
constexpr uint32_t kMovsPcLr = 0xE1B0F00E;     // movs pc, lr       (undefined, SVC: the next instruction)
constexpr uint32_t kMovsPcSp = 0xE1B0F00D;     // movs pc, sp       (prefetch abort: SP_abt holds the restart)
constexpr uint32_t kSubsPcLr4 = 0xE25EF004;    // subs pc, lr, #4   (data abort: past the access; IRQ, FIQ)

// What a program may not contain: what would stop it doing anything further (WFI, with no interrupt to wake it), or
// change what everything after means (CP15, the CPSR's mode, the endianness). A new Op is fuzzed unless it is added
// here. MSR is let through when it writes the CPSR's flags, GE bits and interrupt masks but keeps the mode.
constexpr Op kExcluded[] = {Op::Wfi, Op::Mcr, Op::Mcrr, Op::Cps, Op::Setend, Op::Srs, Op::Rfe, Op::VMsr};

bool wanted(const Insn& in) {
    if (in.op == Op::Msr) {
        const bool keeps_mode = !(in.imm2 & 1u) || (in.has(flag::kImm) && (in.imm & kCpsrMode) == uint32_t(Mode::Svc));
        return !in.has(flag::kSpsr) && !(in.imm2 & 2u) && keeps_mode;
    }
    if (in.op == Op::Mcr && in.imm == ((15u << 16) | cp15(0, 7, 14, 1))) {
        return true;
    }
    return std::find(std::begin(kExcluded), std::end(kExcluded), in.op) == std::end(kExcluded);
}

// Instructions random bits would seldom make, and the JIT runs natively: fixed bits from `value` where `fixed` has
// them, the rest random.
// wanted() then keeps the MSRs that leave the mode alone. A32, or Thumb's first halfword in the low half.
uint32_t rare_word(std::mt19937_64& rng, bool thumb) {
    struct Form {
        uint32_t fixed, value;
    };
    static constexpr Form kArm[] = {
        {0x0FBF0FFFu, 0x010F0000u},  // MRS Rd, CPSR/SPSR
        {0x0FB0FFF0u, 0x0120F000u},  // MSR CPSR/SPSR_<fields>, Rn
        {0x0FB0FF1Fu, 0x0320F013u},  // MSR CPSR/SPSR_<fields>, #imm with the mode Supervisor
        {0x0FF00FF0u, 0x06500F90u},  // UADD8
        {0x0FF00FF0u, 0x06500FF0u},  // USUB8
        {0x0FF00FF0u, 0x06800FB0u},  // SEL
        {0x0FF00FFFu, 0x01900F9Fu},  // LDREX
        {0x0FF00FF0u, 0x01800F90u},  // STREX
        {0x0FFF0FFFu, 0x0E070F3Eu},  // MCR p15, 0, Rt, c7, c14, 1
    };
    static constexpr Form kThumb[] = {
        {0xF0FFFFEFu, 0x8000F3EFu},  // MRS Rd, CPSR/SPSR
        {0xF0FFFFE0u, 0x8000F380u},  // MSR CPSR/SPSR_<fields>, Rn
        {0xF0F0FFF0u, 0xF040FA80u},  // UADD8
        {0xF0F0FFF0u, 0xF040FAC0u},  // USUB8
        {0xF0F0FFF0u, 0xF080FAA0u},  // SEL
        {0x0F00FFF0u, 0x0F00E850u},  // LDREX
        {0x0000FFF0u, 0x0000E840u},  // STREX
        {0x0FFFFFFFu, 0x0F3EEE07u},  // MCR p15, 0, Rt, c7, c14, 1
    };
    const Form& f = thumb ? kThumb[rng() % std::size(kThumb)] : kArm[rng() % std::size(kArm)];
    return (static_cast<uint32_t>(rng()) & ~f.fixed) | f.value;
}

struct Case {
    std::vector<uint32_t> code[2];
    bool thumb[2] = {false, false};
    std::array<uint32_t, 15> regs[2]{};
    std::array<uint64_t, 32> d[2]{};
    uint32_t fpscr[2] = {0, 0};
    uint32_t fpexc[2] = {kFpexcEn, kFpexcEn};
    uint64_t quantum = 1000;
};

// A floating-point word: from the VFP's part of the encoding space (coprocessor 10/11, ARM's 110x and 1110), or one
// of the narrow forms random bits would seldom make -- fixed bits from `value` where `fixed` has them, the rest
// (registers, sizes, alignment) random -- including the Advanced SIMD ones the JIT runs natively. As Thumb encodes
// each when `thumb`.
uint32_t vfp_word(std::mt19937_64& rng, bool thumb) {
    enum class Space : uint8_t { Coprocessor, SimdData, SimdLoadStore };
    struct Form {
        uint32_t fixed, value;
        Space space;
    };
    static constexpr Form kForms[] = {
        {0x0FFF0FFFu, 0x0EF10A10u, Space::Coprocessor},    // VMRS Rt, FPSCR (Rt = 15: APSR_nzcv)
        {0x0FBE0E50u, 0x0EBC0A40u, Space::Coprocessor},    // VCVT{R} to a signed or unsigned integer
        {0x0FBF0E50u, 0x0EB80A40u, Space::Coprocessor},    // VCVT from a signed or unsigned integer
        {0x0FBE0E50u, 0x0EB40A40u, Space::Coprocessor},    // VCMP{E}, with a register or with zero
        {0x0FBF0ED0u, 0x0EB70AC0u, Space::Coprocessor},    // VCVT between single and double
        {0x0FE00F7Fu, 0x0E000A10u, Space::Coprocessor},    // VMOV between a core register and an S register
        {0x0FE00ED0u, 0x0C400A10u, Space::Coprocessor},    // VMOV between two core registers and a D or two S
        {0xFFB00F10u, 0xF2000D00u, Space::SimdData},       // VADD.F32, D or Q
        {0xFFB00F10u, 0xF2200D00u, Space::SimdData},       // VSUB.F32
        {0xFFB00F10u, 0xF3000D10u, Space::SimdData},       // VMUL.F32
        {0xFE800F10u, 0xF2000110u, Space::SimdData},       // VAND, VBIC, VORR, VEOR and the rest of the bitwise ones
        {0xFE800F10u, 0xF2000800u, Space::SimdData},       // VADD, VSUB of integers
        {0xFEB80090u, 0xF2800010u, Space::SimdData},       // VMOV, VMVN, VORR, VBIC of an immediate
        {0xFFB00F90u, 0xF3B00C00u, Space::SimdData},       // VDUP from a scalar
        {0x0F900F5Fu, 0x0E800B10u, Space::Coprocessor},    // VDUP from a core register
        {0xFF900000u, 0xF4000000u, Space::SimdLoadStore},  // VLDn/VSTn, multiple structures
    };
    auto w = static_cast<uint32_t>(rng());
    Space space = Space::Coprocessor;
    if (rng() % 4 == 0) {
        const Form& f = kForms[rng() % std::size(kForms)];
        w = (w & ~f.fixed) | f.value;
        space = f.space;
    } else {
        const uint32_t top = (w & 0x40000000u) ? 0x0C000000u : 0x0E000000u;  // 110x or 1110
        w = (w & ~0x0F000E00u) | top | (top == 0x0C000000u ? (w & 0x01000000u) : 0u) | 0x00000A00u;
    }
    switch (space) {
        case Space::Coprocessor:  // Thumb: 1110 for the condition, first halfword first
            if (thumb) {
                return (0xE000u | ((w >> 16) & 0x0FFFu)) | (w & 0xFFFFu) << 16;
            }
            return (w & 0xF0000000u) == 0xF0000000u ? (w & 0x0FFFFFFFu) | 0xE0000000u : w;
        case Space::SimdData:  // ARM 1111 001U, Thumb 111U 1111
            if (thumb) {
                return (0xEF00u | ((w >> 12) & 0x1000u) | ((w >> 16) & 0xFFu)) | (w & 0xFFFFu) << 16;
            }
            return w;
        case Space::SimdLoadStore:  // ARM 1111 0100, Thumb 1111 1001
            if (thumb) {
                return (0xF900u | ((w >> 16) & 0xFFu)) | (w & 0xFFFFu) << 16;
            }
            return w;
    }
    return w;
}

// D register contents worth computing on: zeros, infinities, NaNs of both kinds, denormals, the edges of the normal
// range, ordinary values -- as doubles, or as two floats.
uint64_t fp_value(std::mt19937_64& rng) {
    static constexpr uint64_t kDoubles[] = {0x0000000000000000ull, 0x8000000000000000ull, 0x7FF0000000000000ull,
                                            0xFFF0000000000000ull, 0x7FF8000000000000ull, 0x7FF0000000000001ull,
                                            0x0000000000000001ull, 0x000FFFFFFFFFFFFFull, 0x0010000000000000ull,
                                            0x7FEFFFFFFFFFFFFFull, 0x3FF0000000000000ull, 0xBFF8000000000000ull,
                                            0x3FD5555555555555ull, 0x4330000000000000ull, 0x41DFFFFFFFC00000ull};
    static constexpr uint32_t kFloats[] = {0x00000000u, 0x80000000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u,
                                           0x7F800001u, 0x00000001u, 0x007FFFFFu, 0x00800000u, 0x7F7FFFFFu,
                                           0x3F800000u, 0xBFC00000u, 0x3EAAAAABu, 0x4B000000u, 0x4F000000u,
                                           0x10000000u, 0x9F812345u};  // (products that underflow, to zero and not)
    switch (rng() % 4) {
        case 0: return kDoubles[rng() % std::size(kDoubles)] ^ (rng() % 4 == 0 ? rng() & 0xFFFF : 0);
        case 1: return uint64_t(kFloats[rng() % std::size(kFloats)]) << 32 | kFloats[rng() % std::size(kFloats)];
        default: return rng();
    }
}

Case make_case(std::mt19937_64& rng) {
    Case c;
    static constexpr uint64_t kQuanta[] = {1, 3, 7, 50, 1000};
    c.quantum = kQuanta[rng() % 5];
    for (int k = 0; k < 2; ++k) {
        c.thumb[k] = (rng() & 1) != 0;
        // half the cases are floating point: half their instructions VFP, their registers worth computing on, and
        // the FPSCR's mode and the VFP's enable not always the defaults
        const bool fp = (rng() & 1) != 0;
        auto& code = c.code[k];
        while (code.size() < kCodeSize / 4) {
            const auto w = fp && (rng() & 1)    ? vfp_word(rng, c.thumb[k])
                           : rng() % 16 == 0 ? rare_word(rng, c.thumb[k])
                                             : static_cast<uint32_t>(rng());
            const Insn in = c.thumb[k] ? decode_thumb(static_cast<uint16_t>(w), static_cast<uint16_t>(w >> 16))
                                       : decode_arm(w);
            if (in.op == Op::Undefined && rng() % 8 != 0) continue;
            if (!wanted(in)) continue;
            code.push_back(w);
        }
        for (uint32_t& r : c.regs[k]) {
            r = (rng() & 1) ? static_cast<uint32_t>(rng() % kRamSize) : static_cast<uint32_t>(rng());
            if (fp && r < kRamSize && (rng() & 1)) {
                r &= ~3u;  // word aligned, as the transfers' fast paths need
            }
        }
        for (uint64_t& v : c.d[k]) v = fp ? fp_value(rng) : rng();
        if (fp) {
            // a few word-aligned bases just below the end of RAM or a page of code, where a multi-word transfer
            // runs off its page into an abort, or into code that must be dropped
            for (int n = 0; n < 4; ++n) {
                const uint32_t edge = rng() & 1 ? kRamSize : kCode[rng() & 1];
                c.regs[k][rng() % 13] = edge - 4 * static_cast<uint32_t>(1 + rng() % 64);
            }
            static constexpr uint32_t kModes[] = {0, 0, 0, 0x00400000u, 0x00800000u, 0x00C00000u, 0x01000000u,
                                                  0x02000000u, 0x03C00000u};
            c.fpscr[k] = kModes[rng() % std::size(kModes)] | static_cast<uint32_t>(rng() & 0xF000009Fu);
            c.fpexc[k] = rng() % 16 == 0 ? 0u : kFpexcEn;
        }
    }
    return c;
}

std::unique_ptr<Machine> make_machine(Engine engine, const Case& c) {
    MachineConfig cfg;
    cfg.cores = 2;
    cfg.engine = engine;
    cfg.quantum_cycles = c.quantum;
    auto m = std::make_unique<Machine>(cfg);
    m->map_ram(0, kRamSize);
    const uint32_t vectors[8] = {kMovsPcLr, kMovsPcLr, kMovsPcLr, kMovsPcSp, kSubsPcLr4, 0, kSubsPcLr4, kSubsPcLr4};
    m->load_image(kVectors, reinterpret_cast<const uint8_t*>(vectors), sizeof vectors);
    for (unsigned k = 0; k < 2; ++k) {
        m->load_image(kCode[k], reinterpret_cast<const uint8_t*>(c.code[k].data()), c.code[k].size() * 4);
        CpuState& s = m->core(k).state;
        s.cp15.vbar = kVectors;
        s.cp15.cpacr = 0x00F00000;
        s.fpexc = c.fpexc[k];
        s.fpscr = c.fpscr[k];
        s.cpsr = uint32_t(Mode::Svc) | kCpsrA | kCpsrI | kCpsrF | (c.thumb[k] ? kCpsrT : 0);
        // SP_abt: where a prefetch abort restarts the program
        s.banked_sp_lr[size_t(Bank::Abt)][0] = kCode[k] | (c.thumb[k] ? 1u : 0u);
        s.spsr[size_t(Bank::Abt)] = s.cpsr;
        for (size_t r = 0; r < 15; ++r) s.r[r] = c.regs[k][r];
        s.d = c.d[k];
        s.pc = kCode[k];
    }
    return m;
}

// The host's floating-point mode, as what differs from the default. The JIT changes it for Advanced SIMD and must put it
// back: left changed, it would change every engine's arithmetic alike (they share the thread), so comparing them could
// never show it.
uint64_t host_float_mode() {
#if defined(__aarch64__)
    uint64_t v = 0;
    asm volatile("mrs %0, fpcr" : "=r"(v));
    return v;
#elif defined(__x86_64__)
    return (_mm_getcsr() & ~0x3Fu) ^ 0x1F80u;  // all but the flags, which nothing here reads
#else
    return 0;
#endif
}

bool compare(Machine& a, Machine& b, std::string* why) {
    if (const uint64_t mode = host_float_mode(); mode != 0) {
        *why = "the host's floating-point mode was left changed: " + std::to_string(mode);
        return false;
    }
    char buf[256];
    for (unsigned k = 0; k < 2; ++k) {
        const CpuState& x = a.core(k).state;
        const CpuState& y = b.core(k).state;
        auto differ = [&](const char* what, uint64_t u, uint64_t v) {
            std::snprintf(buf, sizeof buf, "core %u %s: interpreter %016llx, other %016llx", k, what,
                          static_cast<unsigned long long>(u), static_cast<unsigned long long>(v));
            *why = buf;
            return false;
        };
        for (size_t r = 0; r < 15; ++r) {
            if (x.r[r] != y.r[r]) return differ(("r" + std::to_string(r)).c_str(), x.r[r], y.r[r]);
        }
        if (x.pc != y.pc) return differ("pc", x.pc, y.pc);
        if (x.cpsr != y.cpsr) return differ("cpsr", x.cpsr, y.cpsr);
        if (x.cycles != y.cycles) return differ("cycles", x.cycles, y.cycles);
        if (x.instructions != y.instructions) return differ("instructions", x.instructions, y.instructions);
        if (x.fpscr != y.fpscr) return differ("fpscr", x.fpscr, y.fpscr);
        if (x.event != y.event) return differ("event", x.event, y.event);
        for (size_t r = 0; r < 32; ++r) {
            if (x.d[r] != y.d[r]) return differ(("d" + std::to_string(r)).c_str(), x.d[r], y.d[r]);
        }
        for (size_t bnk = 0; bnk < size_t(Bank::Count_); ++bnk) {
            if (x.banked_sp_lr[bnk] != y.banked_sp_lr[bnk]) return differ("banked sp/lr", bnk, bnk);
            if (x.spsr[bnk] != y.spsr[bnk]) return differ("spsr", x.spsr[bnk], y.spsr[bnk]);
        }
        if (x.usr_r8_12 != y.usr_r8_12 || x.fiq_r8_12 != y.fiq_r8_12) return differ("banked r8-r12", 0, 0);
        if (std::memcmp(&x.cp15, &y.cp15, sizeof x.cp15) != 0) return differ("cp15", 0, 0);
        if (a.core(k).waiting != b.core(k).waiting) return differ("waiting", a.core(k).waiting, b.core(k).waiting);
    }
    const uint8_t* ma = a.host(0);
    const uint8_t* mb = b.host(0);
    for (uint32_t at = 0; at < kRamSize; at += 0x1000) {
        if (std::memcmp(a.host(at), b.host(at), 0x1000) != 0) {
            for (uint32_t i = at; i < at + 0x1000; ++i) {
                if (ma[i] != mb[i]) {
                    std::snprintf(buf, sizeof buf, "memory at %08x: interpreter %02x, other %02x", i, ma[i], mb[i]);
                    *why = buf;
                    return false;
                }
            }
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::string engine_name = "block";
    unsigned cases = 400;
    uint64_t seed = 1;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--engine" && i + 1 < argc) engine_name = argv[++i];
        else if (arg == "--cases" && i + 1 < argc) cases = unsigned(std::strtoul(argv[++i], nullptr, 0));
        else if (arg == "--seed" && i + 1 < argc) seed = std::strtoull(argv[++i], nullptr, 0);
        else {
            std::fprintf(stderr, "usage: armv7_engine_diff --engine block|jit|broken [--cases N] [--seed S]\n");
            return 2;
        }
    }
    const bool broken = engine_name == "broken";
    if (!broken && engine_name != "block" && engine_name != "jit") {
        std::fprintf(stderr, "unknown engine %s\n", engine_name.c_str());
        return 2;
    }
    const Engine engine = engine_name == "jit" ? Engine::Jit : Engine::Block;
    std::mt19937_64 rng(seed);
    unsigned failures = 0;
    uint64_t instructions = 0, invalidated = 0, blocks = 0, native = 0, helpers = 0;
    for (unsigned n = 0; n < cases && failures == 0; ++n) {
        const Case c = make_case(rng);
        auto a = make_machine(Engine::Interpreter, c);
        auto b = make_machine(engine, c);
        uint64_t t = 0;
        const int points = 40;
        const int flip_at = broken ? int(rng() % points) : -1;
        for (int p = 0; p < points; ++p) {
            t += 1 + rng() % 400;
            a->run_until(t);
            b->run_until(t);
            if (p == flip_at) {
                b->core(unsigned(rng() & 1)).state.r[rng() % 13] ^= 1u << (rng() % 32);
            }
            std::string why;
            if (!compare(*a, *b, &why)) {
                std::printf("case %u (quantum %llu, %s/%s), at t=%llu: %s\n", n, static_cast<unsigned long long>(c.quantum),
                            c.thumb[0] ? "T32" : "A32", c.thumb[1] ? "T32" : "A32", static_cast<unsigned long long>(t),
                            why.c_str());
                failures++;
                break;
            }
        }
        instructions += a->core(0).state.instructions + a->core(1).state.instructions;
        if (const auto* js = b->jit_stats()) {
            blocks += js->blocks_run;
            native += js->native;
            helpers += js->helpers;
        }
        invalidated += b->stats().invalidated;
    }
    std::printf("%u cases, %llu instructions, %llu code pages dropped, %u failures\n", cases,
                static_cast<unsigned long long>(instructions), static_cast<unsigned long long>(invalidated), failures);
    if (engine == Engine::Jit) {
        std::printf("jit: %llu blocks run, %llu instructions translated natively, %llu through the helper\n",
                    static_cast<unsigned long long>(blocks), static_cast<unsigned long long>(native),
                    static_cast<unsigned long long>(helpers));
    }
    return failures == 0 ? 0 : 1;
}
