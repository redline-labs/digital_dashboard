// The armv7 translator: a block of decoded instructions to AArch64 code (asmjit a64). Registers:
//   x19 the Context, x20 the CpuState, x21 the core's current software-TLB set (callee-saved: they survive helper calls)
//   w22..w27 the block's cached guest registers, w28 the guest CPSR (callee-saved too)
//   w9..w14 scratch; x15..x17 temporaries; x0..x3 helper arguments
//
// Each native form computes exactly what execute_insn does; armv7_engine_diff holds it to the interpreter. The guest's
// N Z C V sit where the host's do (bits 31..28), and the two architectures agree on what an add, a subtract and a
// subtract with carry do to them -- C is NOT borrow on both -- so the arithmetic runs on the host's flags and copies
// them back, and a guest condition is the host condition two along in asmjit's numbering.
#include <asmjit/core.h>

#include <algorithm>
#include <cstring>
#include <map>

#include "armv7/cpu.h"
#include "armv7/jit.h"
#include "armv7/machine.h"
#include "common/jit/jit_error.h"

#if defined(__aarch64__)
#include <asmjit/a64.h>
#endif

namespace sim::armv7::jit {

#if defined(__aarch64__)

namespace {

using namespace asmjit::a64;
using asmjit::imm;
using asmjit::Label;

constexpr int kCachedRegisters = 6;
const Gp kCached[kCachedRegisters] = {w22, w23, w24, w25, w26, w27};
const Gp kContext = x19;
const Gp kState = x20;
const Gp kSoft = x21;
const Gp kCpsr = w28;
constexpr int32_t kFrameBytes = 96;

constexpr int32_t kStateR = int32_t(offsetof(CpuState, r));
constexpr int32_t kStatePc = int32_t(offsetof(CpuState, pc));
constexpr int32_t kStateCpsr = int32_t(offsetof(CpuState, cpsr));
constexpr int32_t kStateCycles = int32_t(offsetof(CpuState, cycles));
constexpr int32_t kStateInstructions = int32_t(offsetof(CpuState, instructions));
constexpr int32_t kSoftRead = int32_t(offsetof(SoftTlb, read));
constexpr int32_t kSoftWrite = int32_t(offsetof(SoftTlb, write));
constexpr int32_t kSoftExec = int32_t(offsetof(SoftTlb, exec));
constexpr int32_t kEntryTag = int32_t(offsetof(SoftTlbEntry, tag));
constexpr int32_t kEntryPhys = int32_t(offsetof(SoftTlbEntry, phys));
constexpr int32_t kEntryHost = int32_t(offsetof(SoftTlbEntry, host));

int32_t reg_offset(unsigned n) {
    return kStateR + int32_t(4 * n);
}

// ARM condition `cond` (0..13) as asmjit's code
CondCode host_cond(uint32_t cond) {
    return CondCode(uint8_t(cond + 2));
}

// The families with a native form, each a complete list (native() maps every Op onto one, or onto none).
enum class Dp : uint8_t { And, Eor, Sub, Rsb, Add, Adc, Sbc, Rsc, Tst, Teq, Cmp, Cmn, Orr, Mov, Bic, Mvn, Orn };
enum class Simple : uint8_t { Movw, Movt, Mul, Mla, Clz, Uxtb, Uxth, Sxtb, Sxth, Ubfx, Sbfx };
enum class Mem : uint8_t { Ldr, Ldrb, Ldrh, Ldrsb, Ldrsh, Str, Strb, Strh };
enum class Branch : uint8_t { B, Bl, BlxImm, Bx, BlxReg, Cbz, Cbnz };
enum class Multiple : uint8_t { Ldm, Stm };

// The carry a shifter leaves for a logical instruction that sets the flags.
enum class Carry : uint8_t { Unchanged, Zero, One, InW11 };

class Translator {
   public:
    Translator(asmjit::CodeHolder& code, Block& block) : a_(&code), b_(block) {
    }

    // the whole block; returns the body's offset
    void run() {
        choose_cached();
        prologue();
        exit_raw_ = a_.new_label();
        body_ = a_.new_label();
        a_.align(asmjit::AlignMode::kCode, 16);
        a_.bind(body_);
        reload();

        const uint32_t n = b_.count();
        uint32_t pc = b_.va();
        bool ended = false;
        last_native_ = true;
        for (uint32_t k = 0; k < n; ++k) {
            const Insn& in = b_.insns[k];
            k_ = k;
            pc_ = pc;
            next_ = pc + in.length;
            const bool last = k + 1 == n;
            if (native(in, last, &ended)) {
                b_.native++;
                last_native_ = true;
            } else {
                step(in);
                b_.helpers++;
                last_native_ = false;
            }
            pc = next_;
        }
        if (!ended) {
            // fell off the end (the block's size, its page, or a helper instruction that ends it): go on at the next.
            // After a helper (a CPSR write, an exception) the engine loop must look before anything runs.
            if (last_native_) {
                exit_imm(pc, n, b_.thumb());
            } else {
                flush();
                store_imm(kStatePc, pc);
                set_counts(n);
                epilogue();
            }
        }
        a_.bind(exit_raw_);
        epilogue();
    }

    uint64_t body_offset(asmjit::CodeHolder& code) const {
        return code.label_offset_from_base(body_);
    }

   private:
    // ------------------------------------------------------------------------------------- registers and frame

    // The guest registers used most (twice or more), up to kCachedRegisters; never the PC.
    void choose_cached() {
        std::map<unsigned, int> uses;
        for (const Insn& in : b_.insns) {
            for (unsigned r : {unsigned(in.rd), unsigned(in.rn), unsigned(in.rm), unsigned(in.ra)}) {
                if (r < 15) {
                    uses[r]++;
                }
            }
        }
        std::vector<std::pair<int, unsigned>> ranked;
        for (const auto& [r, count] : uses) {
            if (count >= 2) {
                ranked.emplace_back(count, r);
            }
        }
        std::sort(ranked.begin(), ranked.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
        for (size_t k = 0; k < ranked.size() && k < size_t(kCachedRegisters); ++k) {
            cached_.push_back(ranked[k].second);
        }
    }

    const Gp* cached(unsigned n) const {
        for (size_t k = 0; k < cached_.size(); ++k) {
            if (cached_[k] == n) {
                return &kCached[k];
            }
        }
        return nullptr;
    }

    void prologue() {
        a_.sub(sp, sp, imm(kFrameBytes));
        a_.stp(x19, x20, ptr(sp, 0));
        a_.stp(x21, x22, ptr(sp, 16));
        a_.stp(x23, x24, ptr(sp, 32));
        a_.stp(x25, x26, ptr(sp, 48));
        a_.stp(x27, x28, ptr(sp, 64));
        a_.str(x30, ptr(sp, 80));
        a_.mov(kContext, x0);
        a_.ldr(kState, ptr(kContext, kCtxState));
        load_soft();
    }

    void epilogue() {
        a_.ldr(x30, ptr(sp, 80));
        a_.ldp(x27, x28, ptr(sp, 64));
        a_.ldp(x25, x26, ptr(sp, 48));
        a_.ldp(x23, x24, ptr(sp, 32));
        a_.ldp(x21, x22, ptr(sp, 16));
        a_.ldp(x19, x20, ptr(sp, 0));
        a_.add(sp, sp, imm(kFrameBytes));
        a_.ret(x30);
    }

    void load_soft() {
        a_.ldr(kSoft, ptr(kContext, kCtxSoft));
        a_.ldr(kSoft, ptr(kSoft));
    }
    void flush() {
        for (size_t k = 0; k < cached_.size(); ++k) {
            a_.str(kCached[k], ptr(kState, reg_offset(cached_[k])));
        }
        a_.str(kCpsr, ptr(kState, kStateCpsr));
    }
    void reload() {
        for (size_t k = 0; k < cached_.size(); ++k) {
            a_.ldr(kCached[k], ptr(kState, reg_offset(cached_[k])));
        }
        a_.ldr(kCpsr, ptr(kState, kStateCpsr));
    }

    void load_imm(const Gp& d, uint32_t value) {
        a_.movz(d, imm(value & 0xFFFF));
        if (value >> 16) {
            a_.movk(d, imm(value >> 16), lsl(16));
        }
    }
    void load_imm64(const Gp& d, uint64_t value) {
        a_.movz(d, imm(value & 0xFFFF));
        for (uint32_t shift = 16; shift < 64; shift += 16) {
            const uint64_t part = (value >> shift) & 0xFFFF;
            if (part) {
                a_.movk(d, imm(part), lsl(shift));
            }
        }
    }
    void store_imm(int32_t offset, uint32_t value) {
        load_imm(w15, value);
        a_.str(w15, ptr(kState, offset));
    }

    // A guest register's value as a host register: the cached one, or `tmp` loaded (the PC: `pc_value`).
    Gp in_reg(unsigned n, const Gp& tmp, uint32_t pc_value) {
        if (n == 15) {
            load_imm(tmp, pc_value);
            return tmp;
        }
        if (const Gp* c = cached(n)) {
            return *c;
        }
        a_.ldr(tmp, ptr(kState, reg_offset(n)));
        return tmp;
    }
    // Where a result for guest register n can be computed: its cached register, or `tmp` (then commit()).
    Gp out_reg(unsigned n, const Gp& tmp) {
        const Gp* c = cached(n);
        return c ? *c : tmp;
    }
    void commit(unsigned n, const Gp& v) {
        if (const Gp* c = cached(n)) {
            if (c->id() != v.id()) {
                a_.mov(*c, v);
            }
        } else {
            a_.str(v, ptr(kState, reg_offset(n)));
        }
    }

    // CpuState::cycles and ::instructions = the block's start + n
    void set_counts(uint32_t n) {
        for (const auto& [ctx, st] : {std::pair{kCtxStartCycles, kStateCycles},
                                      std::pair{kCtxStartInstructions, kStateInstructions}}) {
            a_.ldr(x15, ptr(kContext, ctx));
            a_.add(x15, x15, imm(n));
            a_.str(x15, ptr(kState, st));
        }
    }

    // ----------------------------------------------------------------------------------------------- exits

    // The block's end, `executed` instructions in, going on at `pc` in the instruction set `thumb`.
    void exit_imm(uint32_t pc, uint32_t executed, bool thumb) {
        load_imm(w15, pc | (thumb ? 1u : 0u));
        exit_key(executed);
    }
    // the same with the next key (pc | T) in w15
    void exit_key(uint32_t executed) {
        flush();
        a_.and_(w16, w15, imm(~1u));
        a_.str(w16, ptr(kState, kStatePc));
        a_.ldr(x16, ptr(kContext, kCtxStartCycles));
        a_.add(x16, x16, imm(executed));
        a_.str(x16, ptr(kState, kStateCycles));
        a_.ldr(x17, ptr(kContext, kCtxStartInstructions));
        a_.add(x17, x17, imm(executed));
        a_.str(x17, ptr(kState, kStateInstructions));
        chain(x16, x17);
    }

    // The next key in w15, the counts so far in x16 (cycles) and x17 (instructions): enter the next block's body
    // when the table has it for this key, translated from the page the pc translates to now, and it ends within the
    // budget; else leave.
    void chain(const Gp& cycles, const Gp& instructions) {
        const Label out = a_.new_label();
        a_.str(cycles, ptr(kContext, kCtxStartCycles));
        a_.str(instructions, ptr(kContext, kCtxStartInstructions));
        // the table's entry for the key
        a_.ubfx(w9, w15, imm(1), imm(kChainTableBits));
        a_.ldr(x10, ptr(kContext, kCtxTable));
        a_.ldr(x10, ptr(x10, x9, lsl(3)));
        a_.cbz(x10, out);
        a_.ldr(w11, ptr(x10, kChainKey));
        a_.cmp(w11, w15);
        a_.b_ne(out);
        // the pc's page translates, now, to the page the block was translated from
        a_.ubfx(w12, w15, imm(12), imm(8));
        a_.add(x12, kSoft, x12, lsl(4));
        a_.ldr(w13, ptr(x12, kSoftExec + kEntryTag));
        a_.and_(w14, w15, imm(0xFFFFF000u));
        a_.cmp(w13, w14);
        a_.b_ne(out);
        a_.ldr(w13, ptr(x12, kSoftExec + kEntryPhys));
        a_.ldr(w14, ptr(x10, kChainPaPage));
        a_.cmp(w14, w13, lsr(12));
        a_.b_ne(out);
        // it ends within the budget
        a_.ldr(w11, ptr(x10, kChainCount));
        a_.add(x12, cycles, x11);
        a_.ldr(x13, ptr(kContext, kCtxBudget));
        a_.cmp(x12, x13);
        a_.b_hi(out);
        a_.str(x12, ptr(kContext, kCtxBlockEnd));
        a_.ldr(x9, ptr(x10, kChainBody));
        a_.br(x9);
        a_.bind(out);
        epilogue();
    }

    // ------------------------------------------------------------------------------------------- the helper

    void call_step(const Insn& in) {
        flush();
        a_.mov(x0, kContext);
        load_imm64(x1, uint64_t(reinterpret_cast<uintptr_t>(&in)));
        load_imm(w2, pc_);
        load_imm(w3, k_);
        a_.ldr(x16, ptr(kContext, kCtxStep));
        a_.blr(x16);
        a_.cbnz(w0, exit_raw_);
        load_soft();
        reload();
    }
    void step(const Insn& in) {
        call_step(in);
    }

    // ---------------------------------------------------------------------------------------- the natives

    uint32_t pc_value(const Insn& in) const {
        const uint32_t v = pc_ + (b_.thumb() ? 4u : 8u);
        return in.has(flag::kAlignPc) ? v & ~3u : v;
    }

    // Branches over the instruction when its condition fails; returns the label to bind after it (or none).
    bool condition(const Insn& in, Label* skip) {
        if (in.cond >= 0xE) {
            return false;
        }
        *skip = a_.new_label();
        a_.and_(w15, kCpsr, imm(0xF0000000u));
        a_.msr(imm(Predicate::SysReg::kNZCV), x15);
        a_.b(host_cond(in.cond ^ 1u), *skip);
        return true;
    }

    // Translates `in` natively if it has a native form. `ended`: the block's exit is written.
    bool native(const Insn& in, bool last, bool* ended) {
        const auto end = [&](bool translated) {
            *ended = translated;
            return translated;
        };
        switch (in.op) {
            case Op::And: return data_processing(in, Dp::And);
            case Op::Eor: return data_processing(in, Dp::Eor);
            case Op::Sub: return data_processing(in, Dp::Sub);
            case Op::Rsb: return data_processing(in, Dp::Rsb);
            case Op::Add: return data_processing(in, Dp::Add);
            case Op::Adc: return data_processing(in, Dp::Adc);
            case Op::Sbc: return data_processing(in, Dp::Sbc);
            case Op::Rsc: return data_processing(in, Dp::Rsc);
            case Op::Tst: return data_processing(in, Dp::Tst);
            case Op::Teq: return data_processing(in, Dp::Teq);
            case Op::Cmp: return data_processing(in, Dp::Cmp);
            case Op::Cmn: return data_processing(in, Dp::Cmn);
            case Op::Orr: return data_processing(in, Dp::Orr);
            case Op::Mov: return data_processing(in, Dp::Mov);
            case Op::Bic: return data_processing(in, Dp::Bic);
            case Op::Mvn: return data_processing(in, Dp::Mvn);
            case Op::Orn: return data_processing(in, Dp::Orn);
            case Op::Movw: return simple(in, Simple::Movw);
            case Op::Movt: return simple(in, Simple::Movt);
            case Op::Mul: return simple(in, Simple::Mul);
            case Op::Mla: return simple(in, Simple::Mla);
            case Op::Clz: return simple(in, Simple::Clz);
            case Op::Uxtb: return simple(in, Simple::Uxtb);
            case Op::Uxth: return simple(in, Simple::Uxth);
            case Op::Sxtb: return simple(in, Simple::Sxtb);
            case Op::Sxth: return simple(in, Simple::Sxth);
            case Op::Ubfx: return simple(in, Simple::Ubfx);
            case Op::Sbfx: return simple(in, Simple::Sbfx);
            case Op::Ldr: return single_transfer(in, Mem::Ldr);
            case Op::Ldrb: return single_transfer(in, Mem::Ldrb);
            case Op::Ldrh: return single_transfer(in, Mem::Ldrh);
            case Op::Ldrsb: return single_transfer(in, Mem::Ldrsb);
            case Op::Ldrsh: return single_transfer(in, Mem::Ldrsh);
            case Op::Str: return single_transfer(in, Mem::Str);
            case Op::Strb: return single_transfer(in, Mem::Strb);
            case Op::Strh: return single_transfer(in, Mem::Strh);
            case Op::Mrc: return mrc(in);
            case Op::Ldm: return block_transfer(in, Multiple::Ldm, last, ended);
            case Op::Stm: return block_transfer(in, Multiple::Stm, last, ended);
            case Op::Nop: case Op::Dmb: case Op::Dsb: case Op::Pld: case Op::Pli:
                return true;  // nothing to do here; the counts are set at the exits
            // branches end blocks, so each is the last
            case Op::B: return last && end(branch(in, Branch::B));
            case Op::Bl: return last && end(branch(in, Branch::Bl));
            case Op::BlxImm: return last && end(branch(in, Branch::BlxImm));
            case Op::Bx: return last && end(branch(in, Branch::Bx));
            case Op::BlxReg: return last && end(branch(in, Branch::BlxReg));
            case Op::Cbz: return last && end(branch(in, Branch::Cbz));
            case Op::Cbnz: return last && end(branch(in, Branch::Cbnz));
            case Op::Undefined: case Op::Umull: case Op::Umlal: case Op::Smull: case Op::Smlal: case Op::Umaal:
            case Op::Mls: case Op::Smulxy: case Op::Smlaxy: case Op::Smulwy: case Op::Smlawy: case Op::Smlalxy:
            case Op::Smuad: case Op::Smusd: case Op::Smlad: case Op::Smlsd: case Op::Smlald: case Op::Smlsld:
            case Op::Smmul: case Op::Smmla: case Op::Smmls: case Op::Qadd: case Op::Qsub: case Op::Qdadd:
            case Op::Qdsub: case Op::Ssat: case Op::Usat: case Op::Ssat16: case Op::Usat16: case Op::Parallel:
            case Op::Rev: case Op::Rev16: case Op::Revsh: case Op::Rbit: case Op::Sel: case Op::Usad8:
            case Op::Usada8: case Op::Pkhbt: case Op::Pkhtb: case Op::Sxtb16: case Op::Uxtb16: case Op::Bfc:
            case Op::Bfi: case Op::Tbb: case Op::Tbh: case Op::It: case Op::Ldrd: case Op::Strd:
            case Op::Ldrex: case Op::Ldrexb: case Op::Ldrexh: case Op::Ldrexd: case Op::Strex:
            case Op::Strexb: case Op::Strexh: case Op::Strexd: case Op::Clrex: case Op::Swp: case Op::Swpb:
            case Op::Mrs: case Op::Msr: case Op::Cps: case Op::Srs: case Op::Rfe: case Op::Setend: case Op::Svc:
            case Op::Bkpt: case Op::Smc: case Op::Yield: case Op::Wfe: case Op::Wfi: case Op::Sev: case Op::Isb:
            case Op::Mcr: case Op::Mcrr: case Op::Mrrc: case Op::VLdr: case Op::VStr: case Op::VLdm:
            case Op::VStm: case Op::VMovCoreS: case Op::VMovCoreD: case Op::VMovCore2S: case Op::VMovCoreScalar:
            case Op::VMovScalarCore: case Op::VMrs: case Op::VMsr: case Op::VMla: case Op::VMls: case Op::VNmla:
            case Op::VNmls: case Op::VNmul: case Op::VMul: case Op::VAdd: case Op::VSub: case Op::VDiv:
            case Op::VMovImm: case Op::VMovReg: case Op::VAbs: case Op::VNeg: case Op::VSqrt: case Op::VCmp:
            case Op::VCmpe: case Op::VCvtFF: case Op::VCvtToFloat: case Op::VCvtToInt: case Op::VCvtFixed:
            case Op::VCvtHalf: case Op::NeonThreeSame: case Op::NeonThreeDiff: case Op::NeonScalar:
            case Op::NeonShift: case Op::NeonMisc: case Op::NeonImm: case Op::NeonExt: case Op::NeonTbl:
            case Op::NeonDup: case Op::NeonLdStMulti: case Op::NeonLdStLane: case Op::NeonLdStAll: case Op::Count_:
                return false;
        }
        return false;
    }

    // Operand 2 (immediate, or a register shifted by an immediate) into w10, and the carry it leaves in *carry
    // (InW11: in w11's bit 0). `want_carry`: compute it (a logical instruction that sets the flags).
    void operand2(const Insn& in, bool want_carry, Carry* carry) {
        *carry = Carry::Unchanged;
        if (in.has(flag::kImm)) {
            load_imm(w10, in.imm);
            if (in.has(flag::kImmCarry)) {
                *carry = (in.imm >> 31) ? Carry::One : Carry::Zero;
            }
            return;
        }
        const Gp m = in_reg(in.rm, w10, pc_value(in));
        const uint32_t n = in.shift_n;
        switch (in.shift_type) {
            case kLsl:
                if (n == 0) {
                    if (m.id() != w10.id()) a_.mov(w10, m);
                    return;
                }
                if (want_carry) {
                    a_.ubfx(w11, m, imm(32 - n), imm(1));
                    *carry = Carry::InW11;
                }
                if (n >= 32) {
                    a_.mov(w10, wzr);
                } else {
                    a_.lsl(w10, m, imm(n));
                }
                return;
            case kLsr:
            case kAsr: {
                if (n == 0) {
                    if (m.id() != w10.id()) a_.mov(w10, m);
                    return;
                }
                if (want_carry) {
                    a_.ubfx(w11, m, imm(std::min(n, 32u) - 1), imm(1));
                    *carry = Carry::InW11;
                }
                if (in.shift_type == kLsr) {
                    if (n >= 32) {
                        a_.mov(w10, wzr);
                    } else {
                        a_.lsr(w10, m, imm(n));
                    }
                } else {
                    a_.asr(w10, m, imm(std::min(n, 31u)));
                }
                return;
            }
            case kRor:
                if ((n & 31) == 0) {
                    if (m.id() != w10.id()) a_.mov(w10, m);
                    if (n != 0 && want_carry) {
                        a_.lsr(w11, w10, imm(31));
                        *carry = Carry::InW11;
                    }
                    return;
                }
                a_.ror(w10, m, imm(n & 31));
                if (want_carry) {
                    a_.lsr(w11, w10, imm(31));
                    *carry = Carry::InW11;
                }
                return;
            default:  // RRX
                a_.and_(w11, m, imm(1));
                *carry = Carry::InW11;
                a_.ubfx(w15, kCpsr, imm(29), imm(1));
                a_.lsr(w10, m, imm(1));
                a_.orr(w10, w10, w15, lsl(31));
                return;
        }
    }

    // N and Z from `r`, and the carry, into the CPSR; V stays
    void logical_flags(const Gp& r, Carry carry) {
        a_.tst(r, r);
        a_.mrs(x15, imm(Predicate::SysReg::kNZCV));
        a_.lsr(w15, w15, imm(30));
        a_.bfi(kCpsr, w15, imm(30), imm(2));
        switch (carry) {
            case Carry::Unchanged:
                break;
            case Carry::Zero:
                a_.and_(kCpsr, kCpsr, imm(~kCpsrC));
                break;
            case Carry::One:
                a_.orr(kCpsr, kCpsr, imm(kCpsrC));
                break;
            case Carry::InW11:
                a_.bfi(kCpsr, w11, imm(29), imm(1));
                break;
        }
    }
    // N Z C V from the host's flags into the CPSR
    void arith_flags() {
        a_.mrs(x15, imm(Predicate::SysReg::kNZCV));
        a_.lsr(w15, w15, imm(28));
        a_.bfi(kCpsr, w15, imm(28), imm(4));
    }
    // the host's flags from the CPSR (for the carry in)
    void flags_in() {
        a_.and_(w15, kCpsr, imm(0xF0000000u));
        a_.msr(imm(Predicate::SysReg::kNZCV), x15);
    }

    bool data_processing(const Insn& in, Dp op) {
        if (in.has(flag::kRegShift) || in.rd == 15) {
            return false;
        }
        const bool flags = in.has(flag::kS) || in.has(flag::kSOutsideIt);  // never inside an IT block (jit.h)
        bool test = false;
        bool logical = false;
        switch (op) {
            case Dp::Tst: case Dp::Teq: test = logical = true; break;
            case Dp::Cmp: case Dp::Cmn: test = true; break;
            case Dp::And: case Dp::Eor: case Dp::Orr: case Dp::Orn: case Dp::Bic: case Dp::Mov: case Dp::Mvn:
                logical = true;
                break;
            case Dp::Sub: case Dp::Rsb: case Dp::Add: case Dp::Adc: case Dp::Sbc: case Dp::Rsc: break;
        }
        Label skip;
        const bool conditional = condition(in, &skip);

        Carry carry = Carry::Unchanged;
        operand2(in, (flags || test) && logical, &carry);
        Gp n = w9;
        if (op != Dp::Mov && op != Dp::Mvn) {
            n = in_reg(in.rn, w9, pc_value(in));
        }
        const Gp r = test ? w12 : out_reg(in.rd, w12);
        const bool s = flags || test;
        switch (op) {
            case Dp::And: case Dp::Tst: a_.and_(r, n, w10); break;
            case Dp::Eor: case Dp::Teq: a_.eor(r, n, w10); break;
            case Dp::Orr: a_.orr(r, n, w10); break;
            case Dp::Orn: a_.orn(r, n, w10); break;
            case Dp::Bic: a_.bic(r, n, w10); break;
            case Dp::Mov: a_.mov(r, w10); break;
            case Dp::Mvn: a_.mvn(r, w10); break;
            case Dp::Add: case Dp::Cmn:
                if (s) a_.adds(r, n, w10); else a_.add(r, n, w10);
                break;
            case Dp::Sub: case Dp::Cmp:
                if (s) a_.subs(r, n, w10); else a_.sub(r, n, w10);
                break;
            case Dp::Rsb:
                if (s) a_.subs(r, w10, n); else a_.sub(r, w10, n);
                break;
            case Dp::Adc:
                flags_in();
                if (s) a_.adcs(r, n, w10); else a_.adc(r, n, w10);
                break;
            case Dp::Sbc:
                flags_in();
                if (s) a_.sbcs(r, n, w10); else a_.sbc(r, n, w10);
                break;
            case Dp::Rsc:
                flags_in();
                if (s) a_.sbcs(r, w10, n); else a_.sbc(r, w10, n);
                break;
        }
        if (s) {
            if (logical) {
                logical_flags(r, carry);
            } else {
                arith_flags();
            }
        }
        if (!test) {
            commit(in.rd, r);
        }
        if (conditional) {
            a_.bind(skip);
        }
        return true;
    }

    // The ones that read only core registers other than the PC (they read s.r[] directly) and set no flags.
    bool simple(const Insn& in, Simple op) {
        const auto pc = [](unsigned r) { return r == 15; };
        bool refuse = pc(in.rd);
        switch (op) {
            case Simple::Movw: case Simple::Movt: break;
            case Simple::Mul:
                refuse = refuse || in.has(flag::kS) || in.has(flag::kSOutsideIt) || pc(in.rn) || pc(in.rm);
                break;
            case Simple::Mla: refuse = refuse || in.has(flag::kS) || pc(in.rn) || pc(in.rm) || pc(in.ra); break;
            case Simple::Clz: case Simple::Uxtb: case Simple::Uxth: case Simple::Sxtb: case Simple::Sxth:
                refuse = refuse || pc(in.rm);
                break;
            case Simple::Ubfx: case Simple::Sbfx: {
                const uint32_t lsb = in.imm2 & 0xFF;
                refuse = refuse || pc(in.rn) || lsb >= 32 || (in.imm2 >> 8) == 0;
                break;
            }
        }
        if (refuse) {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        const Gp r = out_reg(in.rd, w12);
        // the extends: rotate, then extend
        const auto extend = [&](auto&& emit) {
            const Gp m = in_reg(in.rm, w10, 0);
            const uint32_t rot = in.shift_n & 31u;
            if (rot != 0) {
                a_.ror(w10, m, imm(rot));
            } else if (m.id() != w10.id()) {
                a_.mov(w10, m);
            }
            emit();
            if (in.rn != 15) {
                a_.add(r, in_reg(in.rn, w9, 0), w10);
            } else if (r.id() != w10.id()) {
                a_.mov(r, w10);
            }
        };
        switch (op) {
            case Simple::Movw:
                load_imm(r, in.imm);
                break;
            case Simple::Movt:
                a_.mov(w12, in_reg(in.rd, w9, 0));
                a_.movk(w12, imm(in.imm & 0xFFFF), lsl(16));
                if (r.id() != w12.id()) a_.mov(r, w12);
                break;
            case Simple::Mul:
                a_.mul(r, in_reg(in.rn, w9, 0), in_reg(in.rm, w10, 0));
                break;
            case Simple::Mla:
                a_.madd(r, in_reg(in.rn, w9, 0), in_reg(in.rm, w10, 0), in_reg(in.ra, w11, 0));
                break;
            case Simple::Clz:
                a_.clz(r, in_reg(in.rm, w10, 0));
                break;
            case Simple::Uxtb: extend([&] { a_.uxtb(w10, w10); }); break;
            case Simple::Uxth: extend([&] { a_.uxth(w10, w10); }); break;
            case Simple::Sxtb: extend([&] { a_.sxtb(w10, w10); }); break;
            case Simple::Sxth: extend([&] { a_.sxth(w10, w10); }); break;
            case Simple::Ubfx: case Simple::Sbfx: {
                const uint32_t lsb = in.imm2 & 0xFF;
                const uint32_t width = std::min(in.imm2 >> 8, 32 - lsb);
                const Gp n = in_reg(in.rn, w9, 0);
                if (op == Simple::Ubfx) {
                    a_.ubfx(r, n, imm(lsb), imm(width));
                } else {
                    a_.sbfx(r, n, imm(lsb), imm(width));
                }
                break;
            }
        }
        commit(in.rd, r);
        if (conditional) {
            a_.bind(skip);
        }
        return true;
    }

    // LDR/STR and the byte, halfword and signed forms: an immediate offset or a register shifted left.
    bool single_transfer(const Insn& in, Mem op) {
        bool load = true;
        unsigned size = 4;
        switch (op) {
            case Mem::Ldr: break;
            case Mem::Ldrb: case Mem::Ldrsb: size = 1; break;
            case Mem::Ldrh: case Mem::Ldrsh: size = 2; break;
            case Mem::Str: load = false; break;
            case Mem::Strb: load = false; size = 1; break;
            case Mem::Strh: load = false; size = 2; break;
        }
        const bool writeback = in.has(flag::kW) && in.rn != 15;
        if (in.has(flag::kUser) || in.rd == 15 || (writeback && in.rn == in.rd)) {
            return false;
        }
        if (!in.has(flag::kImm) && (in.rm == 15 || in.shift_type != kLsl)) {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        const Label slow = a_.new_label();
        const Label done = a_.new_label();

        const Gp base = in_reg(in.rn, w9, pc_value(in));
        // w12 = the offset address
        if (in.has(flag::kImm)) {
            if (in.imm < 4096) {
                if (in.has(flag::kU)) a_.add(w12, base, imm(in.imm)); else a_.sub(w12, base, imm(in.imm));
            } else {
                load_imm(w10, in.imm);
                if (in.has(flag::kU)) a_.add(w12, base, w10); else a_.sub(w12, base, w10);
            }
        } else {
            const Gp m = in_reg(in.rm, w10, 0);
            const uint32_t n = in.shift_n & 31u;
            if (in.has(flag::kU)) a_.add(w12, base, m, lsl(n)); else a_.sub(w12, base, m, lsl(n));
        }
        const Gp address = in.has(flag::kP) ? w12 : base;
        a_.mov(w13, address);

        // the software TLB's entry for the address: its tag, the alignment, the global monitors (a store)
        const int32_t kind = load ? kSoftRead : kSoftWrite;
        a_.ubfx(w15, w13, imm(12), imm(8));
        a_.add(x15, kSoft, x15, lsl(4));
        a_.ldr(w16, ptr(x15, kind + kEntryTag));
        a_.and_(w17, w13, imm(0xFFFFF000u));
        a_.cmp(w16, w17);
        a_.b_ne(slow);
        if (size > 1) {
            a_.tst(w13, imm(size - 1));
            a_.b_ne(slow);
        }
        if (!load) {
            a_.ldr(x16, ptr(kContext, kCtxMonitors));
            a_.ldr(w16, ptr(x16));
            a_.cbnz(w16, slow);
        }
        a_.ldr(x16, ptr(x15, kind + kEntryHost));
        a_.and_(w17, w13, imm(0xFFFu));
        if (load) {
            const Gp v = out_reg(in.rd, w14);
            switch (op) {
                case Mem::Ldr: a_.ldr(v, ptr(x16, x17)); break;
                case Mem::Ldrb: a_.ldrb(v, ptr(x16, x17)); break;
                case Mem::Ldrh: a_.ldrh(v, ptr(x16, x17)); break;
                case Mem::Ldrsb: a_.ldrsb(v, ptr(x16, x17)); break;
                case Mem::Ldrsh: a_.ldrsh(v, ptr(x16, x17)); break;
                case Mem::Str: case Mem::Strb: case Mem::Strh: break;
            }
            if (writeback) {
                commit(in.rn, w12);
            }
            commit(in.rd, v);
        } else {
            const Gp v = in_reg(in.rd, w14, 0);
            switch (op) {
                case Mem::Str: a_.str(v, ptr(x16, x17)); break;
                case Mem::Strb: a_.strb(v, ptr(x16, x17)); break;
                case Mem::Strh: a_.strh(v, ptr(x16, x17)); break;
                case Mem::Ldr: case Mem::Ldrb: case Mem::Ldrh: case Mem::Ldrsb: case Mem::Ldrsh: break;
            }
            if (writeback) {
                commit(in.rn, w12);
            }
        }
        a_.b(done);
        a_.bind(slow);
        call_step(in);
        a_.bind(done);
        if (conditional) {
            a_.bind(skip);
        }
        return true;
    }

    // BXWritePC to the address in w13: bit 0 is the instruction set (the key is the target with bit 1 cleared in ARM)
    void exit_bx(uint32_t executed) {
        a_.bfi(kCpsr, w13, imm(5), imm(1));
        a_.and_(w16, w13, imm(~2u));
        a_.tst(w13, imm(1));
        a_.csel(w15, w13, w16, imm(uint32_t(CondCode::kNE)));
        exit_key(executed);
    }

    // MRC p15 from a register that is a plain field of the CpuState. MPIDR and TPIDRPRW are not User mode's: there
    // the instruction goes to the helper, which takes it as undefined.
    bool mrc(const Insn& in) {
        if (in.rd == 15 || ((in.imm >> 16) & 0xF) != 15) {
            return false;
        }
        const uint32_t reg = in.imm & 0xFFFF;
        int32_t offset = 0;
        bool privileged = false;
        if (reg == cp15(0, 13, 0, 2)) {
            offset = int32_t(offsetof(CpuState, cp15) + offsetof(Cp15, tpidrurw));
        } else if (reg == cp15(0, 13, 0, 3)) {
            offset = int32_t(offsetof(CpuState, cp15) + offsetof(Cp15, tpidruro));
        } else if (reg == cp15(0, 13, 0, 4)) {
            offset = int32_t(offsetof(CpuState, cp15) + offsetof(Cp15, tpidrprw));
            privileged = true;
        } else if (reg == cp15(0, 0, 0, 5)) {
            offset = int32_t(offsetof(CpuState, mpidr));
            privileged = true;
        } else {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        const Label done = a_.new_label();
        if (privileged) {
            const Label native_read = a_.new_label();
            a_.and_(w15, kCpsr, imm(0x1Fu));
            a_.cmp(w15, imm(0x10u));
            a_.b_ne(native_read);
            call_step(in);
            a_.b(done);
            a_.bind(native_read);
        }
        const Gp r = out_reg(in.rd, w12);
        a_.ldr(r, ptr(kState, offset));
        commit(in.rd, r);
        a_.bind(done);
        if (conditional) {
            a_.bind(skip);
        }
        return true;
    }

    // LDM/STM (PUSH/POP) on one page of memory the software TLB holds; otherwise the helper. A load of the PC is the
    // block's end (an LDM with the PC ends blocks), through BXWritePC.
    bool block_transfer(const Insn& in, Multiple op, bool last, bool* ended) {
        const bool load = op == Multiple::Ldm;
        const uint32_t list = in.reglist;
        const bool loads_pc = load && (list & 0x8000) != 0;
        if (in.has(flag::kUser) || in.has(flag::kReturn) || in.rn == 15 || list == 0 ||
            (loads_pc && (!last || in.cond < 0xE))) {
            return false;
        }
        const uint32_t count = uint32_t(__builtin_popcount(list));
        const bool p = in.has(flag::kP);
        const bool u = in.has(flag::kU);
        // the first address and the new base, from the base
        const int32_t first = u ? (p ? 4 : 0) : (p ? -int32_t(4 * count) : -int32_t(4 * count) + 4);
        const int32_t delta = u ? int32_t(4 * count) : -int32_t(4 * count);

        Label skip;
        const bool conditional = condition(in, &skip);
        const Label slow = a_.new_label();
        const Label done = a_.new_label();
        const Gp base = in_reg(in.rn, w9, 0);
        a_.mov(w12, base);  // the base, as it was
        if (first >= 0) a_.add(w13, w12, imm(uint32_t(first))); else a_.sub(w13, w12, imm(uint32_t(-first)));
        // aligned, all in one page the software TLB holds (and, for a store, no global monitor set)
        const int32_t kind = load ? kSoftRead : kSoftWrite;
        a_.tst(w13, imm(3u));
        a_.b_ne(slow);
        a_.and_(w17, w13, imm(0xFFFu));
        a_.cmp(w17, imm(0x1000u - 4 * count));
        a_.b_hi(slow);
        a_.ubfx(w15, w13, imm(12), imm(8));
        a_.add(x15, kSoft, x15, lsl(4));
        a_.ldr(w16, ptr(x15, kind + kEntryTag));
        a_.and_(w14, w13, imm(0xFFFFF000u));
        a_.cmp(w16, w14);
        a_.b_ne(slow);
        if (!load) {
            a_.ldr(x16, ptr(kContext, kCtxMonitors));
            a_.ldr(w16, ptr(x16));
            a_.cbnz(w16, slow);
        }
        a_.ldr(x16, ptr(x15, kind + kEntryHost));
        a_.add(x16, x16, x17);  // the first word's host address
        int32_t at = 0;
        if (load) {
            if (in.has(flag::kW) && (list & (1u << in.rn)) == 0) {
                if (delta >= 0) a_.add(w14, w12, imm(uint32_t(delta))); else a_.sub(w14, w12, imm(uint32_t(-delta)));
                commit(in.rn, w14);
            }
            for (unsigned i = 0; i < 16; ++i) {
                if ((list & (1u << i)) == 0) {
                    continue;
                }
                if (i == 15) {
                    a_.ldr(w13, ptr(x16, at));
                } else {
                    const Gp r = out_reg(i, w14);
                    a_.ldr(r, ptr(x16, at));
                    commit(i, r);
                }
                at += 4;
            }
        } else {
            for (unsigned i = 0; i < 16; ++i) {
                if ((list & (1u << i)) == 0) {
                    continue;
                }
                Gp v = w14;
                if (i == 15) {
                    load_imm(w14, pc_ + (b_.thumb() ? 4u : 8u));
                } else if (i == in.rn) {
                    v = w12;
                } else {
                    v = in_reg(i, w14, 0);
                }
                a_.str(v, ptr(x16, at));
                at += 4;
            }
            if (in.has(flag::kW)) {
                if (delta >= 0) a_.add(w14, w12, imm(uint32_t(delta))); else a_.sub(w14, w12, imm(uint32_t(-delta)));
                commit(in.rn, w14);
            }
        }
        if (loads_pc) {
            exit_bx(k_ + 1);
            *ended = true;
        } else {
            a_.b(done);
        }
        a_.bind(slow);
        call_step(in);
        a_.bind(done);
        if (conditional) {
            a_.bind(skip);
        }
        return true;
    }

    // The block's last instruction, a branch: its exits.
    bool branch(const Insn& in, Branch op) {
        const bool thumb = b_.thumb();
        const uint32_t n = k_ + 1;
        switch (op) {
            case Branch::B: case Branch::Bl: {
                Label skip;
                const bool conditional = condition(in, &skip);
                if (op == Branch::Bl) {
                    load_imm(w9, thumb ? (pc_ + in.length) | 1u : pc_ + 4);
                    commit(14, w9);
                }
                const uint32_t target = (pc_ + (thumb ? 4u : 8u) + in.imm) & (thumb ? ~1u : ~3u);
                exit_imm(target, n, thumb);
                if (conditional) {
                    a_.bind(skip);
                    exit_imm(next_, n, thumb);
                }
                return true;
            }
            case Branch::BlxImm: {
                if (in.cond < 0xE) {
                    return false;
                }
                if (thumb) {
                    load_imm(w9, (pc_ + 4) | 1u);
                    commit(14, w9);
                    a_.and_(kCpsr, kCpsr, imm(~kCpsrT));
                    exit_imm((((pc_ + 4) & ~3u) + in.imm) & ~3u, n, false);
                } else {
                    load_imm(w9, pc_ + 4);
                    commit(14, w9);
                    a_.orr(kCpsr, kCpsr, imm(kCpsrT));
                    exit_imm((pc_ + 8 + in.imm) & ~1u, n, true);
                }
                return true;
            }
            case Branch::Bx: case Branch::BlxReg: {
                if (in.rm == 15) {
                    return false;
                }
                Label skip;
                const bool conditional = condition(in, &skip);
                const Gp m = in_reg(in.rm, w13, 0);
                a_.mov(w13, m);
                if (op == Branch::BlxReg) {
                    load_imm(w9, thumb ? (pc_ + 2) | 1u : pc_ + 4);
                    commit(14, w9);
                }
                exit_bx(n);
                if (conditional) {
                    a_.bind(skip);
                    exit_imm(next_, n, thumb);
                }
                return true;
            }
            case Branch::Cbz: case Branch::Cbnz: {
                const Label not_taken = a_.new_label();
                const Gp r = in_reg(in.rn, w9, 0);
                if (op == Branch::Cbz) a_.cbnz(r, not_taken); else a_.cbz(r, not_taken);
                exit_imm(pc_ + 4 + in.imm, n, true);
                a_.bind(not_taken);
                exit_imm(next_, n, true);
                return true;
            }
        }
        return false;
    }

    Assembler a_;
    Block& b_;
    std::vector<unsigned> cached_;
    Label exit_raw_;
    Label body_;
    uint32_t k_ = 0;
    uint32_t pc_ = 0;
    uint32_t next_ = 0;
    bool last_native_ = true;
};

}  // namespace

bool host_supported() {
    return true;
}

std::unique_ptr<Block> translate(sim::jit::CodeMemory& memory, uint32_t key, uint32_t pa, std::vector<Insn> insns) {
    auto block = std::make_unique<Block>();
    block->key = key;
    block->pa = pa;
    block->insns = std::move(insns);

    asmjit::CodeHolder code;
    code.init(asmjit::Environment::host());
    Translator t(code, *block);
    t.run();
    if (code.flatten() != asmjit::Error::kOk) {
        throw sim::jit::JitError("asmjit flatten failed");
    }
    const size_t size = code.code_size();
    sim::jit::CodeMemory::WritableScope scope = memory.make_writable();
    auto span = scope.allocate(size);
    if (!span) {
        return nullptr;
    }
    std::byte* runs_at = memory.executable_address(span->data());
    if (code.relocate_to_base(uint64_t(reinterpret_cast<uintptr_t>(runs_at))) != asmjit::Error::kOk ||
        code.copy_flattened_data(span->data(), size) != asmjit::Error::kOk) {
        throw sim::jit::JitError("asmjit relocate/copy failed");
    }
    std::memcpy(&block->entry, &runs_at, sizeof(runs_at));
    block->chain.key = key;
    block->chain.pa_page = pa >> 12;
    block->chain.count = block->count();
    block->chain.body = runs_at + t.body_offset(code);
    block->chain.block = block.get();
    return block;
}

#else

bool host_supported() {
    return false;
}

std::unique_ptr<Block> translate(sim::jit::CodeMemory&, uint32_t, uint32_t, std::vector<Insn>) {
    throw sim::jit::JitError("no armv7 JIT for this host");
}

#endif

// ------------------------------------------------------------------------------------------------ the cache

Block* JitCache::insert(uint32_t key, uint32_t pa, std::vector<Insn> insns) {
    std::unique_ptr<Block> block = translate(memory_, key, pa, insns);
    if (!block) {
        clear();
        collect();
        memory_.reset();
        stats.resets++;
        block = translate(memory_, key, pa, std::move(insns));
        if (!block) {
            return nullptr;
        }
    }
    stats.translated++;
    stats.native += block->native;
    stats.helpers += block->helpers;
    Block* raw = block.get();
    auto it = blocks_.find(key);
    if (it != blocks_.end()) {
        unlink(*it->second);
        dropped_.push_back(std::move(it->second));
        stats.dropped++;
    }
    blocks_[key] = std::move(block);
    by_page_[pa >> 12].push_back(key);
    table_[(key >> 1) & (kChainTableSize - 1)] = &raw->chain;
    return raw;
}

void JitCache::unlink(const Block& block) {
    ChainEntry*& slot = table_[(block.key >> 1) & (kChainTableSize - 1)];
    if (slot == &block.chain) {
        slot = nullptr;
    }
}

void JitCache::drop_page(uint32_t page) {
    auto it = by_page_.find(page);
    if (it == by_page_.end()) {
        return;
    }
    for (uint32_t key : it->second) {
        auto b = blocks_.find(key);
        if (b != blocks_.end() && (b->second->pa >> 12) == page) {
            unlink(*b->second);
            dropped_.push_back(std::move(b->second));
            blocks_.erase(b);
            stats.dropped++;
        }
    }
    by_page_.erase(it);
}

void JitCache::clear() {
    for (auto& [key, block] : blocks_) {
        dropped_.push_back(std::move(block));
        stats.dropped++;
    }
    blocks_.clear();
    by_page_.clear();
    std::fill(table_.begin(), table_.end(), nullptr);
}

}  // namespace sim::armv7::jit
