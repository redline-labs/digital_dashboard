// The interpreter against Unicorn (QEMU's ARM front end, run as a Cortex-A9) on random programs: random A32 and T32
// words, kept when they decode to an operation on registers (integer, VFP or Advanced SIMD), from random register
// files, flags and FPSCR modes, with special floating-point values over-represented. Each program runs on both; the
// core registers, the CPSR's flags, D0-D31 and the FPSCR must agree, and so must whether the program faulted.
//
// The generator keeps UNDEFINED encodings in (both must refuse them) but drops what the architecture leaves
// UNPREDICTABLE -- the PC as an operand or destination, equal RdLo/RdHi -- because there the two may both be right.
//
// A ground truth on the side, not part of the build: nothing in CMake compiles or links Unicorn. Build it by hand
// against a built tree (brew install unicorn), and run it after changing the decoders or the executor:
//
//   c++ -std=c++23 -O2 -ffp-contract=off -DSPDLOG_COMPILED_LIB -Isims/cpu/armv7/include -Isims/common/include \
//       -Ibuild/_deps/spdlog-src/include -idirafter /opt/homebrew/include sims/cpu/armv7/tools/unicorn_oracle.cpp \
//       build/sims/cpu/armv7/libarmv7.a build/_deps/spdlog-build/libspdlog.a -L/opt/homebrew/lib -lunicorn \
//       -o /tmp/armv7_oracle
//   /tmp/armv7_oracle [--seed N] [--programs N] [--verbose] [--arm|--thumb]
//
// Exit 1 on any mismatch, or on an encoding this core refuses and Unicorn runs that is not a known_disagreement.
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "armv7/cpu.h"
#include "armv7/isa.h"

#include <unicorn/unicorn.h>

namespace {

using namespace sim::armv7;

constexpr uint32_t kCode = 0x10000;
constexpr uint32_t kCodeSize = 0x1000;

// ------------------------------------------------------------------------------------------------ generator

struct Gen {
    std::mt19937_64 rng;

    uint32_t u32() { return static_cast<uint32_t>(rng()); }
    uint64_t u64() { return rng(); }
    unsigned below(unsigned n) { return static_cast<unsigned>(rng() % n); }

    uint32_t special32() {
        static constexpr uint32_t k[] = {0x00000000, 0x80000000, 0x3F800000, 0xBF800000, 0x7F800000, 0xFF800000,
                                         0x7FC00000, 0xFFC00001, 0x7F800001, 0xFFA00000, 0x00000001, 0x807FFFFF,
                                         0x00800000, 0x7F7FFFFF, 0x4F000000, 0xCF000000, 0x4F800000, 0x3F000000,
                                         0x47800000, 0x38800000, 0x33800000, 0x477FE000};
        switch (below(4)) {
            case 0: return k[below(sizeof k / sizeof k[0])];
            case 1: return u32() & 0x807FFFFF;  // a denormal (or zero)
            default: return u32();
        }
    }
    uint64_t special64() {
        static constexpr uint64_t k[] = {0, 0x8000000000000000ull, 0x3FF0000000000000ull, 0x7FF0000000000000ull,
                                         0xFFF0000000000000ull, 0x7FF8000000000000ull, 0x7FF0000000000001ull,
                                         0x0000000000000001ull, 0x41E0000000000000ull, 0xC1E0000000000000ull,
                                         0x41F0000000000000ull, 0x3FE0000000000000ull, 0x380FFFFFE0000000ull,
                                         0x47EFFFFFE0000000ull};
        switch (below(5)) {
            case 0: return k[below(sizeof k / sizeof k[0])];
            case 1: return u64() & 0x800FFFFFFFFFFFFFull;
            case 2: return (uint64_t(special32()) << 32) | special32();
            default: return u64();
        }
    }
    uint32_t core_value() {
        static constexpr uint32_t k[] = {0, 1, 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000, 0x8000, 0x7FFF, 0xFFFF8000, 0xFF,
                                         0x80, 31, 32, 33};
        return below(3) == 0 ? k[below(sizeof k / sizeof k[0])] : u32();
    }
};

bool core_reg_ok(unsigned r) {
    return r != 15;
}

// Whether a decoded instruction is one this oracle compares: it touches only registers, never the PC, and is not
// UNPREDICTABLE in a way the two could legitimately disagree on.
bool wanted(const Insn& in) {
    switch (in.op) {
        case Op::Undefined:
            return true;
        case Op::And: case Op::Eor: case Op::Sub: case Op::Rsb: case Op::Add: case Op::Adc: case Op::Sbc:
        case Op::Rsc: case Op::Tst: case Op::Teq: case Op::Cmp: case Op::Cmn: case Op::Orr: case Op::Mov:
        case Op::Bic: case Op::Mvn: case Op::Orn:
            if (in.has(flag::kReturn)) {
                return false;
            }
            return core_reg_ok(in.rd) && core_reg_ok(in.rn) && (in.has(flag::kImm) || core_reg_ok(in.rm)) &&
                   (!in.has(flag::kRegShift) || core_reg_ok(in.ra));
        case Op::Movw: case Op::Movt:
            return core_reg_ok(in.rd);
        case Op::Mul: case Op::Mla: case Op::Mls: case Op::Smulxy: case Op::Smlaxy: case Op::Smulwy:
        case Op::Smlawy: case Op::Smuad: case Op::Smusd: case Op::Smlad: case Op::Smlsd: case Op::Smmul:
        case Op::Smmla: case Op::Smmls: case Op::Usad8: case Op::Usada8:
            return core_reg_ok(in.rd) && core_reg_ok(in.rn) && core_reg_ok(in.rm) && core_reg_ok(in.ra);
        case Op::Umull: case Op::Umlal: case Op::Smull: case Op::Smlal: case Op::Umaal: case Op::Smlalxy:
        case Op::Smlald: case Op::Smlsld:
            return core_reg_ok(in.rd) && core_reg_ok(in.rn) && core_reg_ok(in.rm) && core_reg_ok(in.ra) &&
                   in.rd != in.ra;
        case Op::Qadd: case Op::Qsub: case Op::Qdadd: case Op::Qdsub: case Op::Ssat: case Op::Usat:
        case Op::Ssat16: case Op::Usat16: case Op::Parallel: case Op::Clz: case Op::Rev: case Op::Rev16:
        case Op::Revsh: case Op::Rbit: case Op::Sel: case Op::Pkhbt: case Op::Pkhtb: case Op::Sbfx: case Op::Ubfx:
        case Op::Bfi:
            return core_reg_ok(in.rd) && core_reg_ok(in.rn) && core_reg_ok(in.rm);
        case Op::Sxtb: case Op::Sxth: case Op::Sxtb16: case Op::Uxtb: case Op::Uxth: case Op::Uxtb16:
            return core_reg_ok(in.rd) && core_reg_ok(in.rm);  // rn = 15 is the form without an addend
        case Op::Bfc:
            return core_reg_ok(in.rd);
        case Op::VMla: case Op::VMls: case Op::VNmla: case Op::VNmls: case Op::VNmul: case Op::VMul:
        case Op::VAdd: case Op::VSub: case Op::VDiv: case Op::VMovImm: case Op::VMovReg: case Op::VAbs:
        case Op::VNeg: case Op::VSqrt: case Op::VCmp: case Op::VCmpe: case Op::VCvtFF: case Op::VCvtToFloat:
        case Op::VCvtToInt: case Op::VCvtFixed: case Op::VCvtHalf:
        case Op::NeonThreeSame: case Op::NeonShift: {
            // Unicorn 2.1 on an arm64 host translates a 64-bit-element operation on D registers to a host vector
            // instruction that does not exist (ADD Vd.1D) and dies of SIGILL; and it computes VABD/VABA.S32 as the
            // absolute value of the WRAPPED difference, where the architecture takes it in infinite precision.
            // armv7_test_core covers both.
            const auto op = static_cast<NeonOp>(in.sub);
            if ((op == NeonOp::Vabd || op == NeonOp::Vaba) && in.size == 4) return false;
            return in.size != 8 || in.has(flag::kQuad);
        }
        case Op::NeonMisc: {
            // VTRN/VUZP/VZIP of a register with itself: UNPREDICTABLE
            const auto op = static_cast<NeonOp>(in.sub);
            const bool permute = op == NeonOp::Vtrn || op == NeonOp::Vuzp || op == NeonOp::Vzip;
            return !(permute && in.rd == in.rm);
        }
        case Op::NeonThreeDiff: case Op::NeonScalar: case Op::NeonImm: case Op::NeonExt: case Op::NeonTbl:
            return true;
        case Op::NeonDup:
            return static_cast<NeonOp>(in.sub) != NeonOp::VdupCore || core_reg_ok(in.rd);
        case Op::VMovCoreS: case Op::VMovCoreScalar: case Op::VMovScalarCore:
            return core_reg_ok(in.rd);
        case Op::VMovCoreD: case Op::VMovCore2S:
            return core_reg_ok(in.rd) && core_reg_ok(in.ra) && (!in.has(flag::kToCore) || in.rd != in.ra);
        // branches, memory, system: not register-to-register
        case Op::B: case Op::Bl: case Op::BlxImm: case Op::Bx: case Op::BlxReg: case Op::Cbz: case Op::Cbnz:
        case Op::Tbb: case Op::Tbh: case Op::It: case Op::Ldr: case Op::Ldrb: case Op::Ldrh: case Op::Ldrsb:
        case Op::Ldrsh: case Op::Ldrd: case Op::Str: case Op::Strb: case Op::Strh: case Op::Strd: case Op::Ldm:
        case Op::Stm: case Op::Ldrex: case Op::Ldrexb: case Op::Ldrexh: case Op::Ldrexd: case Op::Strex:
        case Op::Strexb: case Op::Strexh: case Op::Strexd: case Op::Clrex: case Op::Swp: case Op::Swpb:
        case Op::Pld: case Op::Pli: case Op::Mrs: case Op::Msr: case Op::Cps: case Op::Srs: case Op::Rfe:
        case Op::Setend: case Op::Svc: case Op::Bkpt: case Op::Smc: case Op::Nop: case Op::Yield: case Op::Wfe:
        case Op::Wfi: case Op::Sev: case Op::Dmb: case Op::Dsb: case Op::Isb: case Op::Mcr: case Op::Mrc:
        case Op::Mcrr: case Op::Mrrc: case Op::VLdr: case Op::VStr: case Op::VLdm: case Op::VStm: case Op::VMrs:
        case Op::VMsr: case Op::NeonLdStMulti: case Op::NeonLdStLane: case Op::NeonLdStAll: case Op::Count_:
            return false;
    }
}

// ------------------------------------------------------------------------------------------------ the two cores

struct State {
    std::array<uint32_t, 15> r{};
    uint32_t flags = 0;  // NZCVQ and GE
    std::array<uint64_t, 32> d{};
    uint32_t fpscr = 0;
    bool faulted = false;
};

constexpr uint32_t kFlagMask = 0xF80F0000u;

struct Program {
    bool thumb = false;
    std::vector<uint8_t> bytes;
    std::vector<Insn> insns;
};

struct OurEnv {
    const Program* p = nullptr;
    bool faulted = false;

    Fault fetch16(uint32_t va, uint16_t* hw) {
        const uint32_t o = va - kCode;
        if (o + 2 > p->bytes.size()) return {fs::kTranslationSection, 0};
        *hw = static_cast<uint16_t>(p->bytes[o] | (p->bytes[o + 1] << 8));
        return {};
    }
    Fault fetch32(uint32_t va, uint32_t* w) {
        const uint32_t o = va - kCode;
        if (o + 4 > p->bytes.size()) return {fs::kTranslationSection, 0};
        *w = uint32_t(p->bytes[o]) | uint32_t(p->bytes[o + 1]) << 8 | uint32_t(p->bytes[o + 2]) << 16 |
             uint32_t(p->bytes[o + 3]) << 24;
        return {};
    }
    Fault load(uint32_t, unsigned, uint32_t*, bool) { return {fs::kTranslationSection, 0}; }
    Fault store(uint32_t, unsigned, uint32_t, bool) { return {fs::kTranslationSection, 0}; }
    Fault exclusive_mark(uint32_t, unsigned) { return {}; }
    Fault exclusive_check(uint32_t, unsigned, bool* pass) { *pass = false; return {}; }
    void exclusive_clear() {}
    void translation_changed(bool) {}
    void privilege_changed() {}
    void code_changed() {}
    void send_event() {}
    bool read_phys(uint32_t, uint32_t*) { return false; }
    uint64_t cycle_limit() const { return ~uint64_t(0); }
    bool irq_pending() const { return false; }
    bool fiq_pending() const { return false; }
    bool watching() const { return false; }
    bool pc_watched(uint32_t) const { return false; }
    Stop on_exception(Vector, uint32_t) {
        faulted = true;
        return Stop{StopKind::Break, 0, 0};
    }
};

State run_ours(const Program& p, const State& in, uint32_t mode_bits) {
    CpuState s;
    s.cpsr = mode_bits | in.flags | (p.thumb ? kCpsrT : 0);
    for (unsigned i = 0; i < 15; ++i) s.r[i] = in.r[i];
    s.d = in.d;
    s.fpscr = in.fpscr;
    s.fpexc = kFpexcEn;
    s.cp15.cpacr = 0x00F00000;
    s.pc = kCode;
    OurEnv env;
    env.p = &p;
    const uint32_t end = kCode + static_cast<uint32_t>(p.bytes.size());
    while (s.pc != end && !env.faulted) {
        Insn insn;
        uint32_t fault_va = 0;
        if (fetch_decode(s, env, s.pc, &insn, &fault_va)) {
            env.faulted = true;
            break;
        }
        execute_insn(s, env, insn);
    }
    State out;
    for (unsigned i = 0; i < 15; ++i) out.r[i] = s.r[i];
    out.flags = s.cpsr & kFlagMask;
    out.d = s.d;
    out.fpscr = s.fpscr;
    out.faulted = env.faulted;
    return out;
}

struct Unicorn {
    uc_engine* uc = nullptr;
    bool faulted = false;
    uint32_t intno = 0;
    uc_err last_err = UC_ERR_OK;

    void close() {
        if (uc != nullptr) {
            uc_close(uc);
            uc = nullptr;
        }
    }
    ~Unicorn() { close(); }

    bool open() {
        if (uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc) != UC_ERR_OK) return false;
        if (uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A9) != UC_ERR_OK) return false;
        if (uc_mem_map(uc, kCode, kCodeSize, UC_PROT_ALL) != UC_ERR_OK) return false;
        uc_hook hook;
        uc_hook_add(uc, &hook, UC_HOOK_INTR, reinterpret_cast<void*>(&Unicorn::on_intr), this, 1, 0);
        return true;
    }
    static void on_intr(uc_engine* u, uint32_t intno, void* user) {
        static_cast<Unicorn*>(user)->faulted = true;
        static_cast<Unicorn*>(user)->intno = intno;
        uc_emu_stop(u);
    }

    State run(const Program& p, const State& in, uint32_t mode_bits) {
        // A fresh engine per program. Rewriting the code in place leaves Unicorn's translations of it stale (the
        // next program runs the previous one), and flushing them crashes Unicorn 2.1 on an arm64 host.
        close();
        if (!open()) {
            std::fprintf(stderr, "unicorn: cannot reopen\n");
            std::exit(1);
        }
        uc_mem_write(uc, kCode, p.bytes.data(), p.bytes.size());
        uint32_t cpsr = mode_bits | in.flags | (p.thumb ? kCpsrT : 0);
        uc_reg_write(uc, UC_ARM_REG_CPSR, &cpsr);
        uint32_t cpacr = 0x00F00000;
        uc_reg_write(uc, UC_ARM_REG_C1_C0_2, &cpacr);
        uint32_t fpexc = kFpexcEn;
        uc_reg_write(uc, UC_ARM_REG_FPEXC, &fpexc);
        for (int i = 0; i < 13; ++i) {
            uint32_t v = in.r[size_t(i)];
            uc_reg_write(uc, UC_ARM_REG_R0 + i, &v);
        }
        uint32_t sp = in.r[13], lr = in.r[14];
        uc_reg_write(uc, UC_ARM_REG_SP, &sp);
        uc_reg_write(uc, UC_ARM_REG_LR, &lr);
        for (int i = 0; i < 32; ++i) {
            uint64_t v = in.d[size_t(i)];
            uc_reg_write(uc, UC_ARM_REG_D0 + i, &v);
        }
        uint32_t fpscr = in.fpscr;
        uc_reg_write(uc, UC_ARM_REG_FPSCR, &fpscr);
        faulted = false;
        const uint64_t begin = kCode | (p.thumb ? 1u : 0u);
        const uc_err err = uc_emu_start(uc, begin, kCode + p.bytes.size(), 0, p.insns.size() + 4);
        State out;
        out.faulted = faulted || err != UC_ERR_OK;
        last_err = err;
        for (int i = 0; i < 13; ++i) {
            uc_reg_read(uc, UC_ARM_REG_R0 + i, &out.r[size_t(i)]);
        }
        uc_reg_read(uc, UC_ARM_REG_SP, &out.r[13]);
        uc_reg_read(uc, UC_ARM_REG_LR, &out.r[14]);
        uint32_t c = 0;
        uc_reg_read(uc, UC_ARM_REG_CPSR, &c);
        out.flags = c & kFlagMask;
        for (int i = 0; i < 32; ++i) {
            uc_reg_read(uc, UC_ARM_REG_D0 + i, &out.d[size_t(i)]);
        }
        uc_reg_read(uc, UC_ARM_REG_FPSCR, &out.fpscr);
        return out;
    }
};

// Encodings where Unicorn (QEMU) does something other than this core, and this core is the one the architecture
// manual agrees with -- or the manual leaves the choice open. A program that is one of these is not compared.
bool known_disagreement(const Program& p) {
    if (p.insns.size() != 1) {
        return false;
    }
    const uint32_t w = p.insns[0].word;
    const bool thumb32 = p.thumb && p.insns[0].length == 4;
    // as an ARM-form word (T32 Advanced SIMD and VFP rewritten the way the Thumb decoder does)
    uint32_t a = w;
    if (thumb32 && (w >> 24) == 0xEF) a = (w & 0x00FFFFFF) | 0xF2000000;
    if (thumb32 && (w >> 24) == 0xFF) a = (w & 0x00FFFFFF) | 0xF3000000;
    if (thumb32 && (w >> 28) == 0xE) a = (w & 0x0FFFFFFF) | 0xE0000000;
    // VMUL.F32-space with C = 1x (A = 1101, B = 1, U = 1): UNDEFINED; QEMU runs it.
    if ((a & 0xFE000000) == 0xF2000000 && ((a >> 8) & 0xF) == 0xD && (a & 0x10) && (a & (1u << 24)) && (a & (1u << 21))) {
        return true;
    }
    // VQDMLAL/VQDMLSL/VQDMULL (three registers of different lengths) with U = 1: UNDEFINED; QEMU runs them.
    if ((a & 0xFE800050) == 0xF2800000 && ((a >> 20) & 3) != 3 && (a & (1u << 24))) {
        const uint32_t op = (a >> 8) & 0xF;
        if (op == 0x9 || op == 0xB || op == 0xD) return true;
    }
    // VCVT between floating and fixed point with more fraction bits than the size: UNPREDICTABLE.
    if ((a & 0x0FBA0E50) == 0x0EBA0A40) {
        const uint32_t size = (a & 0x80) ? 32 : 16;
        const uint32_t imm = ((a & 0xF) << 1) | ((a >> 5) & 1);
        if (imm > size) return true;
    }
    if (p.thumb && p.insns[0].length == 2) {
        // IT with firstcond 1111: UNPREDICTABLE.
        const uint32_t hw = w & 0xFFFF;
        if ((hw & 0xFF00) == 0xBF00 && (hw & 0xF) != 0 && ((hw >> 4) & 0xF) == 0xF) return true;
    }
    // A T32 store with Rn = PC: UNDEFINED; QEMU stores.
    if (thumb32 && ((w >> 16) & 0xFE1F) == 0xF80F) {
        return true;
    }
    return false;
}

// ------------------------------------------------------------------------------------------------ programs

Program make_program(Gen& g, bool thumb, unsigned length) {
    Program p;
    p.thumb = thumb;
    unsigned tries = 0;
    while (p.insns.size() < length && tries++ < 100000) {
        if (!thumb) {
            uint32_t w = g.u32();
            if ((w >> 28) == 0xF) {
                // the unconditional space holds Advanced SIMD: keep it, with its own top bits
                if (g.below(2) == 0) w = (w & 0x0FFFFFFF) | (0xEu << 28);
            } else if (g.below(4) != 0) {
                w = (w & 0x0FFFFFFF) | (0xEu << 28);  // mostly unconditional
            }
            // Bias towards the coprocessor and SIMD spaces, where most of the semantics are.
            switch (g.below(4)) {
                case 0: w = (w & 0xF0FFF0FF) | 0x0E000A00 | (g.below(2) << 8); break;  // VFP data processing
                case 1: w = (w & 0x01FFFFFF) | 0xF2000000; break;                         // SIMD data processing
                default: break;
            }
            const Insn in = decode_arm(w);
            if (!wanted(in) || (in.op == Op::Undefined && g.below(8) != 0)) continue;
            p.insns.push_back(in);
            for (int b = 0; b < 4; ++b) p.bytes.push_back(static_cast<uint8_t>(w >> (8 * b)));
        } else {
            uint16_t a = static_cast<uint16_t>(g.u32());
            uint16_t b = static_cast<uint16_t>(g.u32());
            switch (g.below(4)) {
                case 0: a = static_cast<uint16_t>((a & 0x01FF) | 0xEE00); b = static_cast<uint16_t>((b & 0xF0FF) | 0x0A00 | (g.below(2) << 8)); break;
                case 1: a = static_cast<uint16_t>((a & 0x10FF) | 0xEF00); break;  // SIMD data processing
                case 2: a = static_cast<uint16_t>(0xE800 | (a & 0x17FF)); break;  // a 32-bit encoding
                default: break;
            }
            const Insn in = decode_thumb(a, b);
            if (in.op == Op::It || !wanted(in) || (in.op == Op::Undefined && g.below(8) != 0)) continue;
            p.insns.push_back(in);
            p.bytes.push_back(static_cast<uint8_t>(a));
            p.bytes.push_back(static_cast<uint8_t>(a >> 8));
            if (in.length == 4) {
                p.bytes.push_back(static_cast<uint8_t>(b));
                p.bytes.push_back(static_cast<uint8_t>(b >> 8));
            }
        }
    }
    return p;
}

State make_state(Gen& g) {
    State s;
    for (auto& r : s.r) r = g.core_value();
    s.flags = g.u32() & kFlagMask;
    for (auto& d : s.d) d = g.special64();
    // RMode, FZ, DN (and AHP) random; the cumulative flags and QC random too (they are sticky)
    s.fpscr = g.u32() & (0x07C0009Fu | kFpscrNzcv | kFpscrQc);
    return s;
}

std::string describe(const Insn& in) {
    char b[32];
    std::snprintf(b, sizeof b, in.length == 2 ? "%04x" : "%08x", in.word);
    return std::string(b) + "  " + disassemble(in, kCode);
}

}  // namespace

int main(int argc, char** argv) {
    uint64_t seed = 1;
    unsigned programs = 200000;
    bool verbose = false;
    int only = -1;  // 0: ARM only, 1: Thumb only
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--seed") && i + 1 < argc) seed = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--programs") && i + 1 < argc) programs = unsigned(std::strtoul(argv[++i], nullptr, 0));
        else if (!std::strcmp(argv[i], "--verbose")) verbose = true;
        else if (!std::strcmp(argv[i], "--arm")) only = 0;
        else if (!std::strcmp(argv[i], "--thumb")) only = 1;
    }
    Gen g{std::mt19937_64(seed)};
    Unicorn uc;
    if (!uc.open()) {
        std::fprintf(stderr, "unicorn: cannot open an ARM Cortex-A9\n");
        return 1;
    }
    unsigned mismatches = 0, both_fault = 0, only_ours = 0, only_theirs = 0, compared = 0;
    std::map<std::string, unsigned> by_op;
    constexpr uint32_t kSvc = 0x13 | kCpsrA | kCpsrI | kCpsrF;
    for (unsigned n = 0; n < programs; ++n) {
        const bool thumb = only < 0 ? (n & 1) != 0 : only == 1;
        const unsigned length = (n % 8 == 0) ? 1 + g.below(6) : 1;
        const Program p = make_program(g, thumb, length);
        if (p.insns.empty() || known_disagreement(p)) continue;
        const State in = make_state(g);
        const State ours = run_ours(p, in, kSvc);
        const State theirs = uc.run(p, in, kSvc);
        ++compared;
        if (ours.faulted || theirs.faulted) {
            if (ours.faulted && theirs.faulted) {
                ++both_fault;
                continue;
            }
            // One refused what the other ran: only a single instruction pins down which.
            if (p.insns.size() == 1) {
                ours.faulted ? ++only_ours : ++only_theirs;
                const std::string key = std::string(ours.faulted ? "ours-undef " : "theirs-undef ") +
                                        disassemble(p.insns[0], kCode).substr(0, disassemble(p.insns[0], kCode).find(' '));
                if (by_op[key]++ < 2 || verbose) {
                    std::printf("%s: %s %s (unicorn: err %d, exception %u)\n",
                                ours.faulted ? "only ours faulted" : "only unicorn faulted", p.thumb ? "T" : "A",
                                describe(p.insns[0]).c_str(),
                                int(uc.last_err), uc.intno);
                }
            }
            continue;
        }
        std::string diff;
        char b[160];
        for (unsigned i = 0; i < 15; ++i) {
            if (ours.r[i] != theirs.r[i]) {
                std::snprintf(b, sizeof b, " r%u %08x/%08x (was %08x)", i, ours.r[i], theirs.r[i], in.r[i]);
                diff += b;
            }
        }
        if (ours.flags != theirs.flags) {
            std::snprintf(b, sizeof b, " flags %08x/%08x (was %08x)", ours.flags, theirs.flags, in.flags);
            diff += b;
        }
        for (unsigned i = 0; i < 32; ++i) {
            if (ours.d[i] != theirs.d[i]) {
                std::snprintf(b, sizeof b, " d%u %016" PRIx64 "/%016" PRIx64 " (was %016" PRIx64 ")", i, ours.d[i],
                              theirs.d[i], in.d[i]);
                diff += b;
            }
        }
        if (ours.fpscr != theirs.fpscr) {
            std::snprintf(b, sizeof b, " fpscr %08x/%08x (was %08x)", ours.fpscr, theirs.fpscr, in.fpscr);
            diff += b;
        }
        if (diff.empty()) continue;
        ++mismatches;
        std::string key = p.thumb ? "T " : "A ";
        if (p.insns.size() == 1) {
            const std::string d = disassemble(p.insns[0], kCode);
            key += d.substr(0, d.find(' '));
        } else {
            key += "sequence";
        }
        if (by_op[key]++ < 3 || verbose) {
            std::printf("MISMATCH (ours/unicorn) after:\n");
            for (const Insn& i : p.insns) std::printf("    %s\n", describe(i).c_str());
            if (p.insns.size() == 1 && p.insns[0].op >= Op::NeonThreeSame && p.insns[0].op <= Op::NeonTbl) {
                const Insn& i = p.insns[0];
                std::printf("    inputs: d%u %016" PRIx64 " %016" PRIx64 "  d%u %016" PRIx64 " %016" PRIx64 "\n", i.rn,
                            in.d[i.rn & 31], in.d[(i.rn + 1) & 31], i.rm, in.d[i.rm & 31], in.d[(i.rm + 1) & 31]);
            }
            std::printf("   %s\n", diff.c_str());
        }
    }
    std::printf("\n%u programs compared: %u mismatches, %u both faulted, %u only ours faulted, %u only unicorn faulted\n",
                compared, mismatches, both_fault, only_ours, only_theirs);
    for (const auto& [k, v] : by_op) std::printf("  %6u  %s\n", v, k.c_str());
    // Refusing what the part runs is a decode bug as surely as a wrong register. The reverse is not: Unicorn
    // refuses encodings whose should-be-zero/one fields are wrong, which the architecture leaves UNPREDICTABLE and
    // this core (like the part) executes, so those are counted above but do not fail the run.
    return (mismatches != 0 || only_ours != 0) ? 1 : 0;
}

