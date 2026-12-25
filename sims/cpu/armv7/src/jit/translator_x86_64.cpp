// The armv7 translator for x86-64 hosts (asmjit, System V ABI). Registers while generated code runs:
//
//   rbx                  the CpuState; the core's Context lies at a fixed offset from it
//   r15                  the core's current software-TLB set
//   r14d                 the budget: cycles left before the limit once the running block ends
//   edi ebp r8d..r13d    eight guest registers (kHostOf), in the same place in every block
//   eax ecx edx esi      temporaries
//
// The guest registers most code uses stay in host registers from block to block, so a linked exit is one jump: the
// block it goes to charges its cycles to the budget and runs. The other guest registers are operands in the CpuState.
//
// N Z C V live in Context::flags as LAHF and SETO leave them (kFlag*), with C inverted: a compare then stores the
// host's flags as they are, and every ARM condition is one of the host's. `eflags_` says whether the host's own flags
// still hold them, so a branch after a compare is one jump. The CPSR in the CpuState has the rest; the stubs put the
// two together when the CpuState is handed back.
//
// The VFP runs on SSE in the host's default mode. Where x86 is not ARM to the bit the instruction goes to the helper: a
// NaN result (x86's default NaN is the negative one, and it propagates another operand), and a result of the smallest
// normal magnitude (ARM detects tininess before rounding, x86 after, and they differ there alone). By then the host has
// raised at most flags ARM raises too. MXCSR keeps the flags until the CpuState is handed back.
//
// Each native form computes exactly what execute_insn does; armv7_engine_diff holds it to the interpreter.
#if defined(__x86_64__)

#include <asmjit/core.h>
#include <asmjit/x86.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <optional>
#include <string>

#include "armv7/cpu.h"
#include "armv7/jit.h"
#include "armv7/machine.h"
#include "armv7/neon.h"
#include "common/jit/jit_error.h"
#include "jit/backend.h"

namespace sim::armv7::jit {

namespace {

using namespace asmjit::x86;
using asmjit::imm;
using asmjit::Label;
using asmjit::Operand;

const Gp kState = rbx;
const Gp kSoft = r15;
const Gp kBudget = r14d;

struct HostRegister {
    unsigned guest;
    Gp host;
};
const HostRegister kHostRegisters[] = {{0, edi},  {1, ebp},  {2, r8d},   {3, r9d},
                                       {4, r10d}, {5, r11d}, {12, r12d}, {13, r13d}};

const Gp* host_of(unsigned guest) {
    for (const HostRegister& h : kHostRegisters) {
        if (h.guest == guest) {
            return &h.host;
        }
    }
    return nullptr;
}

constexpr int32_t kStateR = int32_t(offsetof(CpuState, r));
constexpr int32_t kStatePc = int32_t(offsetof(CpuState, pc));
constexpr int32_t kStateCpsr = int32_t(offsetof(CpuState, cpsr));
constexpr int32_t kStateCycles = int32_t(offsetof(CpuState, cycles));
constexpr int32_t kStateInstructions = int32_t(offsetof(CpuState, instructions));
constexpr int32_t kStateD = int32_t(offsetof(CpuState, d));
constexpr int32_t kStateFpscr = int32_t(offsetof(CpuState, fpscr));
constexpr int32_t kSoftRead = int32_t(offsetof(SoftTlb, read));
constexpr int32_t kSoftWrite = int32_t(offsetof(SoftTlb, write));
constexpr int32_t kSoftExec = int32_t(offsetof(SoftTlb, exec));
constexpr int32_t kEntryTag = int32_t(offsetof(SoftTlbEntry, tag));
constexpr int32_t kEntryPhys = int32_t(offsetof(SoftTlbEntry, phys));
constexpr int32_t kEntryHost = int32_t(offsetof(SoftTlbEntry, host));

// Context::flags: byte 0 is V, byte 1 what LAHF leaves in AH.
constexpr uint32_t kFlagV = 0x0001;
constexpr uint32_t kFlagNotC = 0x0100;
constexpr uint32_t kFlagZ = 0x4000;
constexpr uint32_t kFlagN = 0x8000;
// ...which in this order are V C Z N: PEXT and PDEP turn them into CPSR[31:28] and back
constexpr uint32_t kFlagMask = kFlagV | kFlagNotC | kFlagZ | kFlagN;

constexpr uint32_t kMxcsrDefault = 0x1F80;
constexpr uint64_t kMaxBudget = uint64_t(1) << 30;

Mem reg_mem(unsigned n) {
    return dword_ptr(kState, kStateR + int32_t(4 * n));
}
// S<n> is the low (even n) or high half of D<n/2>, so it is the n-th word of the D registers
int32_t s_offset(unsigned n) {
    return kStateD + int32_t(4 * n);
}
int32_t d_offset(unsigned n) {
    return kStateD + int32_t(8 * n);
}

// An assembler's mistakes (an operand no instruction takes) as exceptions, at the instruction.
class Thrower final : public asmjit::ErrorHandler {
   public:
    void handle_error(asmjit::Error, const char* message, asmjit::BaseEmitter*) override {
        throw sim::jit::JitError(std::string("armv7 jit: ") + message);
    }
};

// ARM condition `cond` (0..13) on the host's flags, C inverted.
CondCode host_cond(uint32_t cond) {
    static constexpr CondCode kCodes[] = {
        CondCode::kZ,  CondCode::kNZ, CondCode::kAE, CondCode::kB,  CondCode::kS, CondCode::kNS, CondCode::kO,
        CondCode::kNO, CondCode::kA,  CondCode::kBE, CondCode::kGE, CondCode::kL, CondCode::kG,  CondCode::kLE};
    return kCodes[cond];
}

// ================================================================================================ the stubs

// Runs an instruction the generated code does not, with the CpuState whole: `left` instructions of the block remain,
// this one included, and `budget` is r14d. The new budget, or negative: leave, the CpuState is as it should be.
int64_t step(Context* ctx, const Insn* insn, uint32_t pc, uint32_t left, uint32_t budget) {
    ctx->block_end = ctx->end - budget;
    ctx->start_cycles = ctx->block_end - left;
    ctx->start_instructions = ctx->start_cycles - ctx->lag;
    if (ctx->step(ctx, insn, pc, 0) != 0) {
        return -1;
    }
    // (the helper has seen that the block still ends within the budget)
    const uint64_t remaining = std::min(ctx->budget - ctx->block_end, kMaxBudget);
    ctx->end = ctx->block_end + remaining;
    return int64_t(remaining);
}

// Context::quick for the code: `meta` has the size, from bit 8 the Quick, and from bit 16 the instructions left of the
// block, this one included. Returns the value loaded (a store's address, an exclusive store's status) and the new
// budget, or kNotQuick with nothing done.
constexpr uint64_t kNotQuick = ~uint64_t(0);
struct QuickResult {
    uint64_t value;   // rax
    uint64_t budget;  // rdx
};
QuickResult quick(Context* ctx, uint32_t va, uint32_t meta, uint32_t next_pc, uint32_t value, uint32_t budget) {
    ctx->block_end = ctx->end - budget;
    ctx->start_cycles = ctx->block_end - (meta >> 16);
    ctx->start_instructions = ctx->start_cycles - ctx->lag;
    ctx->state->pc = next_pc;
    const auto kind = static_cast<Quick>((meta >> 8) & 0xFF);
    bool leave = false;
    if (!ctx->quick(ctx, va, meta & 0xFF, kind, &value, &leave)) {
        return {0, kNotQuick};
    }
    ctx->leave = leave ? 1 : 0;
    const uint64_t remaining = leave ? 0 : std::min(ctx->budget - ctx->block_end, kMaxBudget);
    ctx->end = (leave ? ctx->start_cycles + 1 : ctx->block_end) + remaining;
    return {kind == Quick::Store ? va : value, remaining};
}

class StubEmitter {
   public:
    StubEmitter(asmjit::CodeHolder& code, int32_t context) : a_(&code), context_(context) {
    }

    Label enter, leave, leave_by_link, step_label, quick_label;

    void run() {
        enter = a_.new_label();
        leave = a_.new_label();
        leave_by_link = a_.new_label();
        step_label = a_.new_label();
        quick_label = a_.new_label();
        const Label out = a_.new_label();

        // enter(CpuState* rdi, SoftTlb* rsi, uint32_t budget edx, void* code rcx)
        a_.bind(enter);
        for (const Gp& r : {rbx, rbp, r12, r13, r14, r15}) {
            a_.push(r);
        }
        a_.sub(rsp, imm(8));  // calls from here are aligned
        a_.mov(kState, rdi);
        a_.mov(kSoft, rsi);
        a_.mov(kBudget, edx);
        a_.mov(rsi, rcx);
        load();
        // the host's flags are the guest's too: code entered at an instruction may have been left them by the last
        a_.mov(eax, ctx32(kCtxFlags));
        a_.add(al, imm(0x7F));  // overflows on V
        a_.sahf();
        a_.jmp(rsi);

        // The CpuState whole again but for its pc, which the generated code has written.
        a_.align(asmjit::AlignMode::kCode, 16);
        a_.bind(leave_by_link);  // the Link in rcx
        a_.mov(ctx64(kCtxLink), rcx);
        a_.bind(leave);
        store();
        a_.mov(eax, kBudget);
        a_.mov(rcx, ctx64(kCtxEnd));
        a_.sub(rcx, rax);
        a_.mov(qword_ptr(kState, kStateCycles), rcx);
        a_.sub(rcx, ctx64(kCtxLag));
        a_.mov(qword_ptr(kState, kStateInstructions), rcx);
        a_.bind(out);
        a_.add(rsp, imm(8));
        for (const Gp& r : {r15, r14, r13, r12, rbp, rbx}) {
            a_.pop(r);
        }
        a_.ret();

        // step(rsi the Insn, edx its pc, ecx the instructions left): called; returns to go on, else leaves
        a_.align(asmjit::AlignMode::kCode, 16);
        a_.bind(step_label);
        a_.sub(rsp, imm(8));
        a_.mov(ptr(rsp), rcx);
        a_.push(rdx);
        a_.push(rsi);
        store();
        a_.pop(rsi);
        a_.pop(rdx);
        a_.mov(rcx, ptr(rsp));
        a_.lea(rdi, ptr(kState, context_));
        a_.mov(r8d, kBudget);
        a_.mov(rax, imm(uint64_t(reinterpret_cast<uintptr_t>(&step))));
        a_.call(rax);
        a_.add(rsp, imm(8));
        a_.test(rax, rax);
        const Label go_on = a_.new_label();
        a_.jns(go_on);
        a_.add(rsp, imm(8));  // the return address
        a_.jmp(out);
        a_.bind(go_on);
        a_.mov(kBudget, eax);
        load();
        a_.ret();

        // quick(eax the address, edx its meta, ecx the next pc, esi a store's value): called; eax the result, or the
        // zero flag set. Only the guest registers a call may lose are kept: nobody looks at the CpuState's.
        a_.align(asmjit::AlignMode::kCode, 16);
        a_.bind(quick_label);
        counter();
        for (const Gp& r : {rdi, r8, r9, r10, r11}) {
            a_.push(r);
        }
        a_.stmxcsr(ctx32(kCtxMxcsr));
        a_.mov(r8d, esi);
        a_.mov(esi, eax);
        a_.mov(r9d, kBudget);
        a_.lea(rdi, ptr(kState, context_));
        a_.mov(rax, imm(uint64_t(reinterpret_cast<uintptr_t>(&quick))));
        a_.call(rax);
        for (const Gp& r : {r11, r10, r9, r8, rdi}) {
            a_.pop(r);
        }
        a_.ldmxcsr(ctx32(kCtxMxcsr));
        const Label no = a_.new_label();
        a_.cmp(rdx, imm(-1));
        a_.je(no);
        a_.mov(kBudget, edx);
        a_.bind(no);
        a_.ret();
    }

   private:
    Mem ctx32(int32_t offset) const {
        return dword_ptr(kState, context_ + offset);
    }
    Mem ctx64(int32_t offset) const {
        return qword_ptr(kState, context_ + offset);
    }

    // The head of `quick`: a load of the word a device's free-running counter is at, as Machine::device_read has it.
    void counter() {
        constexpr auto kCounter = int32_t(offsetof(SoftTlb, counter));
        using Counter = common::FreeRunningCounter;
        const Label no = a_.new_label();
        a_.cmp(eax, dword_ptr(kSoft, kCounter + int32_t(offsetof(SoftCounter, va))));
        a_.jne(no);
        a_.cmp(dx, imm(4 | (uint32_t(Quick::Load) << 8)));
        a_.jne(no);
        a_.mov(rsi, ptr(kSoft, kCounter + int32_t(offsetof(SoftCounter, counter))));
        a_.test(rsi, rsi);
        a_.jz(no);
        a_.push(rcx);
        a_.push(rdx);
        // the tick: this instruction counted, or later if the other core has been there
        a_.shr(edx, imm(16));
        a_.mov(rcx, ctx64(kCtxEnd));
        a_.sub(rcx, kBudget.r64());
        a_.sub(rcx, rdx);
        a_.inc(rcx);
        a_.mov(rdx, ctx64(kCtxBusNow));
        a_.cmp(rcx, ptr(rdx));
        a_.cmovb(rcx, ptr(rdx));
        const Label ask = a_.new_label();
        a_.cmp(rcx, ptr(rsi, int32_t(offsetof(Counter, until))));
        a_.jae(ask);
        a_.cmp(rcx, ptr(rsi, int32_t(offsetof(Counter, base))));
        a_.jb(ask);
        a_.mov(ptr(rdx), rcx);
        a_.sub(rcx, ptr(rsi, int32_t(offsetof(Counter, base))));
        a_.mov(edx, dword_ptr(rsi, int32_t(offsetof(Counter, shift))));
        a_.shrx(rcx, rcx, rdx);
        a_.add(rcx, ptr(rsi, int32_t(offsetof(Counter, value))));
        a_.mov(eax, ecx);
        a_.mov(ctx32(kCtxLeave), imm(0));
        a_.add(rsp, imm(16));
        a_.test(rsp, rsp);  // (not zero: done)
        a_.ret();
        a_.bind(ask);
        a_.pop(rdx);
        a_.pop(rcx);
        a_.bind(no);
    }

    // the guest registers, N Z C V and a clean floating-point status, from the CpuState
    void load() {
        for (const HostRegister& h : kHostRegisters) {
            a_.mov(h.host, reg_mem(h.guest));
        }
        a_.mov(eax, dword_ptr(kState, kStateCpsr));
        a_.shr(eax, imm(28));
        a_.mov(ecx, imm(kFlagMask));
        a_.pdep(eax, eax, ecx);
        a_.xor_(eax, imm(kFlagNotC));
        a_.mov(ctx32(kCtxFlags), eax);
        a_.mov(ctx32(kCtxMxcsr), imm(kMxcsrDefault));
        a_.ldmxcsr(ctx32(kCtxMxcsr));
    }
    // ...and back
    void store() {
        for (const HostRegister& h : kHostRegisters) {
            a_.mov(reg_mem(h.guest), h.host);
        }
        a_.mov(eax, ctx32(kCtxFlags));
        a_.xor_(eax, imm(kFlagNotC));
        a_.mov(ecx, imm(kFlagMask));
        a_.pext(eax, eax, ecx);
        a_.shl(eax, imm(28));
        a_.mov(ecx, dword_ptr(kState, kStateCpsr));
        a_.and_(ecx, imm(0x0FFFFFFF));
        a_.or_(eax, ecx);
        a_.mov(dword_ptr(kState, kStateCpsr), eax);
        // MXCSR's IE, ZE OE UE PE are the FPSCR's IOC, DZC OFC UFC IXC one place up (its DE, bit 1, is not ARM's)
        const Label none = a_.new_label();
        a_.stmxcsr(ctx32(kCtxMxcsr));
        a_.mov(eax, ctx32(kCtxMxcsr));
        a_.test(eax, imm(0x3D));
        a_.jz(none);
        a_.mov(ecx, eax);
        a_.and_(ecx, imm(1));
        a_.shr(eax, imm(1));
        a_.and_(eax, imm(0x1E));
        a_.or_(eax, ecx);
        a_.or_(dword_ptr(kState, kStateFpscr), eax);
        a_.bind(none);
    }

    Assembler a_;
    int32_t context_;
};

// ============================================================================================ the translator

// Which of the host's flags are the guest's right now, as Context::flags has them.
enum class Eflags : uint8_t { None, NZ, All };

// The families with a native form, each a complete list (native() maps every Op onto one, or onto none).
enum class Dp : uint8_t { And, Eor, Sub, Rsb, Add, Adc, Sbc, Rsc, Tst, Teq, Cmp, Cmn, Orr, Mov, Bic, Mvn, Orn };
enum class Simple : uint8_t { Movw, Movt, Mul, Mla, Mls, Umull, Umlal, Smull, Smlal, Clz, Rev, Rev16, Revsh, Rbit,
                              Uxtb, Uxth, Sxtb, Sxth, Ubfx, Sbfx, Bfc, Bfi };
enum class Single : uint8_t { Ldr, Ldrb, Ldrh, Ldrsb, Ldrsh, Str, Strb, Strh };
enum class Branch : uint8_t { B, Bl, BlxImm, Bx, BlxReg, Cbz, Cbnz };
enum class Vfp : uint8_t { Mla, Mls, Nmla, Nmls, Nmul, Mul, Add, Sub, Div, MovImm, MovReg, Abs, Neg, Sqrt, Cmp, Cmpe,
                           CvtFF, CvtToFloat, CvtToInt };

// The carry a shifter leaves for a logical instruction that sets the flags.
enum class Carry : uint8_t { Unchanged, Zero, One, NotInDl };

class Translator {
   public:
    Translator(asmjit::CodeHolder& code, const Stubs& stubs, Block& block, const uint8_t* page)
        : code_(code), a_(&code), stubs_(stubs), context_(stubs.context_offset), b_(block), page_(page) {
        code.set_error_handler(&thrower_);
    }

    void run() {
        find_dead_flags();
        const uint32_t n = b_.count();

        // Entered from another page: the pc must translate, now, to the page this was translated from.
        checked_ = a_.new_label();
        const Label elsewhere = a_.new_label();
        const auto exec = int32_t(((b_.va() >> 12) & (kSoftEntries - 1)) * sizeof(SoftTlbEntry)) + kSoftExec;
        a_.bind(checked_);
        a_.cmp(dword_ptr(kSoft, exec + kEntryTag), imm(int32_t(b_.va() & ~0xFFFu)));
        a_.jne(elsewhere);
        a_.cmp(dword_ptr(kSoft, exec + kEntryPhys), imm(int32_t(b_.pa & ~0xFFFu)));
        a_.jne(elsewhere);

        body_ = a_.new_label();
        a_.align(asmjit::AlignMode::kCode, 16);
        a_.bind(body_);
        const Label too_long = a_.new_label();
        a_.sub(kBudget, imm(n));
        a_.js(too_long);

        uint32_t pc = b_.va();
        bool ended = false;
        for (uint32_t k = 0; k < n; ++k) {
            const Insn& in = b_.insns[k];
            k_ = k;
            pc_ = pc;
            next_ = pc + in.length;
            last_ = k + 1 == n;
            wrote_flags_ = false;
            b_.at.push_back(static_cast<uint32_t>(a_.offset()));
            if (native(in, &ended)) {
                b_.native++;
                if (!wrote_flags_) {
                    eflags_ = Eflags::None;
                }
            } else {
                call_step(in);
                b_.helpers++;
                if (last_ && ends_block(in) && !keeps_mode(in)) {
                    // (a CPSR write, a wait, an exception): the engine loop must look before anything runs
                    leave_at(next_);
                    ended = true;
                }
            }
            pc = next_;
        }
        if (!ended) {
            exit_to(pc, b_.thumb());
        }

        for (const Slow& s : slow_) {
            a_.bind(s.entry);
            k_ = s.k;
            pc_ = s.pc;
            next_ = s.pc + b_.insns[s.k].length;
            if (s.device) {
                device_access(b_.insns[s.k], *s.device, s.done);
            }
            call_step(b_.insns[s.k]);
            a_.jmp(s.done);
        }
        a_.bind(too_long);
        a_.add(kBudget, imm(n));
        a_.bind(elsewhere);
        leave_at(b_.va());
        std::vector<Label> stubs;
        for (Link& link : b_.links) {
            const Label& stub = link_stubs_[size_t(&link - b_.links.data())];
            a_.bind(stub);
            a_.mov(dword_ptr(kState, kStatePc), imm(int32_t(link.key & ~1u)));
            a_.mov(rcx, imm(uint64_t(reinterpret_cast<uintptr_t>(&link))));
            a_.jmp(imm(uint64_t(reinterpret_cast<uintptr_t>(stubs_.leave_by_link))));
        }
    }

    // (after run())
    void finish(Offsets* offsets) {
        offsets->body = code_.label_offset_from_base(body_);
        offsets->checked = code_.label_offset_from_base(checked_);
        for (size_t k = 0; k < b_.links.size(); ++k) {
            b_.links[k].stub_offset = static_cast<uint32_t>(code_.label_offset_from_base(link_stubs_[k]));
        }
    }

   private:
    // ------------------------------------------------------------------------------------------- operands

    Mem ctx32(int32_t offset) const {
        return dword_ptr(kState, context_ + offset);
    }
    Mem ctx64(int32_t offset) const {
        return qword_ptr(kState, context_ + offset);
    }
    Mem flags_mem() const {
        return dword_ptr(kState, context_ + kCtxFlags);
    }
    // the byte of Context::flags LAHF fills
    Mem flags_ah() const {
        return byte_ptr(kState, context_ + kCtxFlags + 1);
    }

    uint32_t pc_value(const Insn& in) const {
        const uint32_t v = pc_ + (b_.thumb() ? 4u : 8u);
        return in.has(flag::kAlignPc) ? v & ~3u : v;
    }

    // Guest register n as an operand to read: its host register, its place in the CpuState, or (the PC) a constant.
    Operand operand(unsigned n, uint32_t pc_value) const {
        if (n == 15) {
            return imm(int32_t(pc_value));
        }
        if (const Gp* h = host_of(n)) {
            return *h;
        }
        return reg_mem(n);
    }
    void load(const Gp& d, unsigned n, uint32_t pc_value = 0) {
        a_.emit(Inst::kIdMov, d, operand(n, pc_value));
    }
    // Guest register n in a host register: its own, or `tmp` loaded.
    Gp in_reg(unsigned n, const Gp& tmp, uint32_t pc_value = 0) {
        if (const Gp* h = host_of(n)) {
            return *h;
        }
        load(tmp, n, pc_value);
        return tmp;
    }
    // Where a result for guest register n can be computed: its own host register, or `tmp` (then commit()).
    static Gp out_reg(unsigned n, const Gp& tmp) {
        const Gp* h = host_of(n);
        return h ? *h : tmp;
    }
    void move(const Gp& d, const Gp& v) {
        if (d.id() != v.id()) {
            a_.mov(d, v);
        }
    }
    void commit(unsigned n, const Gp& v) {
        if (const Gp* h = host_of(n)) {
            move(*h, v);
        } else {
            a_.mov(reg_mem(n), v);
        }
    }

    // ---------------------------------------------------------------------------------------------- exits

    // Leaves to the engine loop with the block's cycles charged and the pc `pc`.
    void leave_at(uint32_t pc) {
        a_.mov(dword_ptr(kState, kStatePc), imm(int32_t(pc)));
        a_.jmp(imm(uint64_t(reinterpret_cast<uintptr_t>(stubs_.leave))));
    }

    // A new link to `pc`: the label of the stub it starts out going to. note_jump() after the jump to it.
    Label new_link(uint32_t pc, bool thumb) {
        Link link;
        link.key = (thumb ? pc & ~1u : pc & ~3u) | (thumb ? 1u : 0u);
        link.same_page = (pc >> 12) == (b_.va() >> 12);
        b_.links.push_back(link);
        link_stubs_.push_back(a_.new_label());
        return link_stubs_.back();
    }
    // The jump just assembled ends in the last link's displacement (a jump to a label ahead is always a long one).
    void note_jump() {
        b_.links.back().jump_offset = static_cast<uint32_t>(a_.offset() - 4);
    }
    void exit_to(uint32_t pc, bool thumb) {
        a_.long_().jmp(new_link(pc, thumb));
        note_jump();
    }

    // BXWritePC to eax: bit 0 is the instruction set.
    void exit_bx() {
        const Label other_state = a_.new_label();
        const Label go = a_.new_label();
        a_.test(eax, imm(1));
        if (b_.thumb()) {
            a_.jnz(go);
            a_.and_(dword_ptr(kState, kStateCpsr), imm(int32_t(~kCpsrT)));
            a_.and_(eax, imm(~3));
        } else {
            a_.jnz(other_state);
            a_.and_(eax, imm(~3));
            a_.jmp(go);
            a_.bind(other_state);
            a_.or_(dword_ptr(kState, kStateCpsr), imm(int32_t(kCpsrT)));
        }
        a_.bind(go);
        exit_key();
    }
    // To the key (pc | T) in eax: through the table, or to the engine loop.
    void exit_key() {
        const Label miss = a_.new_label();
        a_.mov(ecx, eax);
        a_.and_(ecx, imm((kChainTableSize - 1) << 1));
        a_.mov(rdx, ctx64(kCtxTable));
        a_.mov(rdx, ptr(rdx, rcx, 2));
        a_.cmp(dword_ptr(rdx, kChainKey), eax);
        a_.jne(miss);
        a_.jmp(qword_ptr(rdx, kChainChecked));
        a_.bind(miss);
        a_.and_(eax, imm(~1));
        a_.mov(dword_ptr(kState, kStatePc), eax);
        a_.jmp(imm(uint64_t(reinterpret_cast<uintptr_t>(stubs_.leave))));
    }

    // ----------------------------------------------------------------------------------------- the helper

    void call_step(const Insn& in) {
        a_.mov(rsi, imm(uint64_t(reinterpret_cast<uintptr_t>(&in))));
        a_.mov(edx, imm(pc_));
        a_.mov(ecx, imm(b_.count() - k_));
        a_.call(imm(uint64_t(reinterpret_cast<uintptr_t>(stubs_.step))));
        eflags_ = Eflags::None;
    }
    // The way to the helper for the instruction being translated, out of line; it comes back to `done`.
    Label slow_path(const Label& done) {
        slow_.push_back({a_.new_label(), done, k_, pc_, std::nullopt});
        return slow_.back().entry;
    }

    // ------------------------------------------------------------------------------------------ conditions

    // An instruction that ends its block and yet, when the helper says to go on, leaves the next one's code as good as
    // it was: no new mode, translation or VFP state.
    static bool keeps_mode(const Insn& in) {
        const bool load = in.op == Op::Ldrex || in.op == Op::Ldrexb || in.op == Op::Ldrexh || in.op == Op::Ldrexd;
        const bool store = in.op == Op::Strex || in.op == Op::Strexb || in.op == Op::Strexh || in.op == Op::Strexd;
        const bool cache_maintenance = in.op == Op::Mcr && ((in.imm >> 16) & 0xF) == 15 &&
                                       ((in.imm & 0xFFFF) & cp15(0, 15, 0, 0)) == cp15(0, 7, 0, 0);
        return load || store || cache_maintenance || in.op == Op::Sev || in.op == Op::Isb;
    }

    // Whether what an instruction does to N Z C V can never be seen: the next to touch them sets them all, and nothing
    // in between can hand the CpuState to anyone.
    void find_dead_flags() {
        const uint32_t n = b_.count();
        dead_flags_.assign(n, false);
        bool dead = false;
        for (uint32_t k = n; k-- > 0;) {
            const Insn& in = b_.insns[k];
            dead_flags_[k] = dead;
            dead = in.cond >= 0xE && (sets_all_flags(in) || (dead && ignores_flags(in)));
        }
    }
    static bool in_place(const Insn& in) {
        return !in.has(flag::kRegShift) && in.rd != 15;
    }
    static bool sets_all_flags(const Insn& in) {
        if (in.op == Op::Cmp || in.op == Op::Cmn) {
            return !in.has(flag::kRegShift) && (in.has(flag::kImm) || in.shift_type != kRrx);
        }
        const bool arithmetic = in.op == Op::Add || in.op == Op::Sub || in.op == Op::Rsb;
        return arithmetic && in_place(in) && (in.has(flag::kImm) || in.shift_type != kRrx) &&
               (in.has(flag::kS) || in.has(flag::kSOutsideIt));
    }
    // (a short list of what surely runs in place and neither reads nor writes them)
    static bool ignores_flags(const Insn& in) {
        const bool moves = in.op == Op::Add || in.op == Op::Sub || in.op == Op::Mov || in.op == Op::Orr ||
                           in.op == Op::And || in.op == Op::Eor || in.op == Op::Bic || in.op == Op::Mvn;
        return in.op == Op::Movw || in.op == Op::Movt ||
               (moves && in_place(in) && !in.has(flag::kS) && !in.has(flag::kSOutsideIt) &&
                (in.has(flag::kImm) || in.shift_type != kRrx));
    }

    // Jumps to `to` when condition `cond` (0..13) holds. Changes the host's flags only when they are not the guest's.
    void jump_if(uint32_t cond, const Label& to, bool link = false) {
        const auto jump = [&](CondCode c) {
            if (link) {
                a_.long_().j(c, to);
            } else {
                a_.j(c, to);
            }
        };
        const bool nz_only = cond < 2 || cond == 4 || cond == 5;
        if (eflags_ == Eflags::All || (eflags_ == Eflags::NZ && nz_only)) {
            jump(host_cond(cond));
            return;
        }
        // one or two flags are a test of their bits in memory; the signed comparisons need the host's back
        const CondCode set = CondCode::kNZ, clear = CondCode::kZ;
        const auto test = [&](uint32_t bits, CondCode c) {
            a_.test(flags_ah(), imm(bits >> 8));
            jump(c);
        };
        switch (cond) {
            case 0: test(kFlagZ, set); return;
            case 1: test(kFlagZ, clear); return;
            case 2: test(kFlagNotC, clear); return;
            case 3: test(kFlagNotC, set); return;
            case 4: test(kFlagN, set); return;
            case 5: test(kFlagN, clear); return;
            case 6: a_.test(byte_ptr(kState, context_ + kCtxFlags), imm(kFlagV)); jump(set); return;
            case 7: a_.test(byte_ptr(kState, context_ + kCtxFlags), imm(kFlagV)); jump(clear); return;
            case 8: test(kFlagNotC | kFlagZ, clear); return;
            case 9: test(kFlagNotC | kFlagZ, set); return;
            default:
                a_.movzx(eax, word_ptr(kState, context_ + kCtxFlags));
                a_.add(al, imm(0x7F));  // OF = V
                a_.sahf();
                jump(host_cond(cond));
                return;
        }
    }
    // Jumps over the instruction when its condition fails; false when it has none. The label is to be bound after it.
    bool condition(const Insn& in, Label* skip) {
        if (in.cond >= 0xE) {
            return false;
        }
        *skip = a_.new_label();
        jump_if(in.cond ^ 1u, *skip);
        return true;
    }
    void end_condition(bool conditional, const Label& skip) {
        if (conditional) {
            a_.bind(skip);
            wrote_flags_ = false;  // on one of the two ways here
        }
    }

    // The host's flags, of an arithmetic instruction (C inverted already), are the guest's.
    void arith_flags() {
        if (!dead_flags_[k_]) {
            a_.lahf();
            a_.set(CondCode::kO, al);
            a_.mov(word_ptr(kState, context_ + kCtxFlags), ax);
        }
        eflags_ = dead_flags_[k_] ? Eflags::None : Eflags::All;
        wrote_flags_ = true;
    }
    // The carry logical_flags() will need, into edx (before the instruction: nothing after may change the flags).
    void prepare_carry(Carry carry) {
        if (carry == Carry::Unchanged) {
            a_.movzx(edx, flags_ah());
            a_.and_(edx, imm(1));
        }
    }
    // N and Z of `r`, and the carry (in edx: prepare_carry(), or the shifter's); V stays.
    void logical_flags(const Gp& r, Carry carry) {
        a_.test(r, r);
        a_.lahf();
        a_.movzx(eax, ah);
        switch (carry) {
            case Carry::Unchanged: case Carry::NotInDl: a_.lea(eax, ptr(rax, rdx)); break;
            case Carry::Zero: a_.lea(eax, ptr(rax, 1)); break;
            case Carry::One: break;
        }
        a_.mov(flags_ah(), al);
        eflags_ = Eflags::NZ;
        wrote_flags_ = true;
    }
    // CF = the guest's C, inverted
    void borrow_in() {
        a_.bt(flags_mem(), imm(8));
    }

    // -------------------------------------------------------------------------------------- the instructions

    // Translates `in` natively if it has a native form. `ended`: the block's exit is written.
    bool native(const Insn& in, bool* ended) {
        const auto end = [&](bool translated) {
            *ended = translated;
            return translated;
        };
        switch (in.op) {
            case Op::And: return data_processing(in, Dp::And, ended);
            case Op::Eor: return data_processing(in, Dp::Eor, ended);
            case Op::Sub: return data_processing(in, Dp::Sub, ended);
            case Op::Rsb: return data_processing(in, Dp::Rsb, ended);
            case Op::Add: return data_processing(in, Dp::Add, ended);
            case Op::Adc: return data_processing(in, Dp::Adc, ended);
            case Op::Sbc: return data_processing(in, Dp::Sbc, ended);
            case Op::Rsc: return data_processing(in, Dp::Rsc, ended);
            case Op::Tst: return data_processing(in, Dp::Tst, ended);
            case Op::Teq: return data_processing(in, Dp::Teq, ended);
            case Op::Cmp: return data_processing(in, Dp::Cmp, ended);
            case Op::Cmn: return data_processing(in, Dp::Cmn, ended);
            case Op::Orr: return data_processing(in, Dp::Orr, ended);
            case Op::Mov: return data_processing(in, Dp::Mov, ended);
            case Op::Bic: return data_processing(in, Dp::Bic, ended);
            case Op::Mvn: return data_processing(in, Dp::Mvn, ended);
            case Op::Orn: return data_processing(in, Dp::Orn, ended);
            case Op::Movw: return simple(in, Simple::Movw);
            case Op::Movt: return simple(in, Simple::Movt);
            case Op::Mul: return simple(in, Simple::Mul);
            case Op::Mla: return simple(in, Simple::Mla);
            case Op::Mls: return simple(in, Simple::Mls);
            case Op::Umull: return simple(in, Simple::Umull);
            case Op::Umlal: return simple(in, Simple::Umlal);
            case Op::Smull: return simple(in, Simple::Smull);
            case Op::Smlal: return simple(in, Simple::Smlal);
            case Op::Clz: return simple(in, Simple::Clz);
            case Op::Rev: return simple(in, Simple::Rev);
            case Op::Rev16: return simple(in, Simple::Rev16);
            case Op::Revsh: return simple(in, Simple::Revsh);
            case Op::Rbit: return simple(in, Simple::Rbit);
            case Op::Uxtb: return simple(in, Simple::Uxtb);
            case Op::Uxth: return simple(in, Simple::Uxth);
            case Op::Sxtb: return simple(in, Simple::Sxtb);
            case Op::Sxth: return simple(in, Simple::Sxth);
            case Op::Ubfx: return simple(in, Simple::Ubfx);
            case Op::Sbfx: return simple(in, Simple::Sbfx);
            case Op::Bfc: return simple(in, Simple::Bfc);
            case Op::Bfi: return simple(in, Simple::Bfi);
            case Op::Ldr: return single_transfer(in, Single::Ldr, ended);
            case Op::Ldrb: return single_transfer(in, Single::Ldrb, ended);
            case Op::Ldrh: return single_transfer(in, Single::Ldrh, ended);
            case Op::Ldrsb: return single_transfer(in, Single::Ldrsb, ended);
            case Op::Ldrsh: return single_transfer(in, Single::Ldrsh, ended);
            case Op::Str: return single_transfer(in, Single::Str, ended);
            case Op::Strb: return single_transfer(in, Single::Strb, ended);
            case Op::Strh: return single_transfer(in, Single::Strh, ended);
            case Op::Ldrd: return dual_transfer(in, true);
            case Op::Strd: return dual_transfer(in, false);
            case Op::Ldm: return block_transfer(in, true, ended);
            case Op::Stm: return block_transfer(in, false, ended);
            case Op::Mrc: return mrc(in);
            case Op::Mcr: return mcr(in);
            case Op::Ldrex: return synchronise(in, Quick::LoadExclusive, 4);
            case Op::Ldrexb: return synchronise(in, Quick::LoadExclusive, 1);
            case Op::Ldrexh: return synchronise(in, Quick::LoadExclusive, 2);
            case Op::Strex: return synchronise(in, Quick::StoreExclusive, 4);
            case Op::Strexb: return synchronise(in, Quick::StoreExclusive, 1);
            case Op::Strexh: return synchronise(in, Quick::StoreExclusive, 2);
            case Op::Sev: return synchronise(in, Quick::SendEvent, 0);
            case Op::Parallel: return parallel(in);
            case Op::Sel: return sel(in);
            case Op::Mrs: return mrs(in);
            case Op::Msr: return last_ && end(msr(in));
            case Op::Nop: case Op::Dmb: case Op::Dsb: case Op::Pld: case Op::Pli:
                wrote_flags_ = eflags_ != Eflags::None;  // nothing assembled: they are as they were
                return true;
            // branches end blocks, so each is the last
            case Op::B: return last_ && end(branch(in, Branch::B));
            case Op::Bl: return last_ && end(branch(in, Branch::Bl));
            case Op::BlxImm: return last_ && end(branch(in, Branch::BlxImm));
            case Op::Bx: return last_ && end(branch(in, Branch::Bx));
            case Op::BlxReg: return last_ && end(branch(in, Branch::BlxReg));
            case Op::Cbz: return last_ && end(branch(in, Branch::Cbz));
            case Op::Cbnz: return last_ && end(branch(in, Branch::Cbnz));
            case Op::VLdr: case Op::VStr: return vfp_single(in);
            case Op::VLdm: case Op::VStm: return vfp_multiple(in);
            case Op::VMovCoreS: case Op::VMovCoreD: case Op::VMovCore2S: return vfp_move(in);
            case Op::VMrs: return vmrs(in);
            case Op::VMla: return vfp_data(in, Vfp::Mla);
            case Op::VMls: return vfp_data(in, Vfp::Mls);
            case Op::VNmla: return vfp_data(in, Vfp::Nmla);
            case Op::VNmls: return vfp_data(in, Vfp::Nmls);
            case Op::VNmul: return vfp_data(in, Vfp::Nmul);
            case Op::VMul: return vfp_data(in, Vfp::Mul);
            case Op::VAdd: return vfp_data(in, Vfp::Add);
            case Op::VSub: return vfp_data(in, Vfp::Sub);
            case Op::VDiv: return vfp_data(in, Vfp::Div);
            case Op::VMovImm: return vfp_data(in, Vfp::MovImm);
            case Op::VMovReg: return vfp_data(in, Vfp::MovReg);
            case Op::VAbs: return vfp_data(in, Vfp::Abs);
            case Op::VNeg: return vfp_data(in, Vfp::Neg);
            case Op::VSqrt: return vfp_data(in, Vfp::Sqrt);
            case Op::VCmp: return vfp_data(in, Vfp::Cmp);
            case Op::VCmpe: return vfp_data(in, Vfp::Cmpe);
            case Op::VCvtFF: return vfp_data(in, Vfp::CvtFF);
            case Op::VCvtToFloat: return vfp_data(in, Vfp::CvtToFloat);
            case Op::VCvtToInt: return vfp_data(in, Vfp::CvtToInt);
            case Op::NeonLdStMulti: return neon_multiple(in);
            case Op::NeonThreeSame: case Op::NeonImm: case Op::NeonDup: return neon_data(in);
            case Op::Undefined: case Op::Umaal: case Op::Smulxy: case Op::Smlaxy: case Op::Smulwy: case Op::Smlawy:
            case Op::Smlalxy: case Op::Smuad: case Op::Smusd: case Op::Smlad: case Op::Smlsd: case Op::Smlald:
            case Op::Smlsld: case Op::Smmul: case Op::Smmla: case Op::Smmls: case Op::Qadd: case Op::Qsub:
            case Op::Qdadd: case Op::Qdsub: case Op::Ssat: case Op::Usat: case Op::Ssat16: case Op::Usat16:
            case Op::Usad8: case Op::Usada8: case Op::Pkhbt: case Op::Pkhtb:
            case Op::Sxtb16: case Op::Uxtb16: case Op::Tbb: case Op::Tbh: case Op::It:
            case Op::Ldrexd: case Op::Strexd: case Op::Clrex: case Op::Swp: case Op::Swpb: case Op::Cps:
            case Op::Srs: case Op::Rfe:
            case Op::Setend: case Op::Svc: case Op::Bkpt: case Op::Smc: case Op::Yield: case Op::Wfe: case Op::Wfi:
            case Op::Isb: case Op::Mcrr: case Op::Mrrc: case Op::VMovCoreScalar:
            case Op::VMovScalarCore: case Op::VMsr: case Op::VCvtFixed: case Op::VCvtHalf:
            case Op::NeonThreeDiff: case Op::NeonScalar: case Op::NeonShift: case Op::NeonMisc:
            case Op::NeonExt: case Op::NeonTbl: case Op::NeonLdStLane: case Op::NeonLdStAll:
            case Op::Count_:
                return false;
        }
        return false;
    }

    // Operand 2 as something to read: a constant, a register, a word of the CpuState, or (shifted) ecx. The carry it
    // leaves in *carry (NotInDl: inverted, in edx). `want_carry`: compute it. Uses eax, ecx and edx.
    Operand operand2(const Insn& in, bool want_carry, Carry* carry) {
        *carry = Carry::Unchanged;
        if (in.has(flag::kImm)) {
            if (in.has(flag::kImmCarry)) {
                *carry = (in.imm >> 31) ? Carry::One : Carry::Zero;
            }
            return imm(int32_t(in.imm));
        }
        if (in.has(flag::kRegShift)) {
            return shifted_by_register(in);
        }
        const uint32_t n = in.shift_n;
        const uint32_t pc = pc_value(in);
        // the carry is what the host's shift leaves in CF
        const auto shifted = [&] {
            if (want_carry) {
                a_.set(CondCode::kAE, dl);
                a_.movzx(edx, dl);
                *carry = Carry::NotInDl;
            }
            return ecx;
        };
        if (in.shift_type == kRrx) {
            load(ecx, in.rm, pc);
            borrow_in();
            a_.cmc();
            a_.rcr(ecx, imm(1));
            return shifted();
        }
        if (n == 0) {
            return operand(in.rm, pc);
        }
        load(ecx, in.rm, pc);
        if (n >= 32) {
            if (in.shift_type == kAsr) {
                a_.sar(ecx, imm(31));
                a_.bt(ecx, imm(0));
                return shifted();
            }
            if (in.shift_type == kRor) {  // by 32: the value, its top bit the carry
                a_.bt(ecx, imm(31));
                return shifted();
            }
            a_.bt(ecx, imm(in.shift_type == kLsl ? 0 : 31));
            if (n > 32) {
                a_.clc();
            }
            a_.mov(ecx, imm(0));  // (leaves CF)
            return shifted();
        }
        switch (in.shift_type) {
            case kLsl: a_.shl(ecx, imm(n)); break;
            case kLsr: a_.shr(ecx, imm(n)); break;
            case kAsr: a_.sar(ecx, imm(n)); break;
            default: a_.ror(ecx, imm(n)); break;
        }
        return shifted();
    }

    // (the amount is the register's low byte: 32 and up empties the register, and a rotation goes round)
    Operand shifted_by_register(const Insn& in) {
        const uint32_t pc = pc_value(in);
        load(edx, in.ra);
        if (in.shift_type == kRor) {
            load(eax, in.rm, pc);
            a_.mov(ecx, edx);
            a_.ror(eax, cl);
            a_.mov(ecx, eax);
            return ecx;
        }
        load(ecx, in.rm, pc);
        a_.movzx(edx, dl);
        if (in.shift_type == kAsr) {
            a_.mov(eax, imm(31));
            a_.cmp(edx, eax);
            a_.cmova(edx, eax);
            a_.sarx(ecx, ecx, edx);
            return ecx;
        }
        if (in.shift_type == kLsl) a_.shlx(ecx, ecx, edx); else a_.shrx(ecx, ecx, edx);
        a_.cmp(edx, imm(32));
        a_.sbb(eax, eax);
        a_.and_(ecx, eax);
        return ecx;
    }

    static bool same(const Operand& o, const Gp& r) {
        return o.is_reg() && o.as<Gp>().id() == r.id();
    }

    bool data_processing(const Insn& in, Dp op, bool* ended) {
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
        const bool flags = test || in.has(flag::kS) || in.has(flag::kSOutsideIt);  // never inside an IT block (jit.h)
        const bool to_pc = !test && in.rd == 15;
        if (in.has(flag::kRegShift) && (in.ra == 15 || (flags && logical))) {
            return false;
        }
        if (to_pc && (flags || in.has(flag::kReturn) || b_.thumb() || !last_)) {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);

        Carry carry = Carry::Unchanged;
        Operand m = operand2(in, flags && logical, &carry);
        const Operand n = operand(in.rn, pc_value(in));
        if (flags && logical) {
            prepare_carry(carry);
        }
        // An addition that sets no flags to a register of its own is an address calculation.
        if (!flags && !to_pc && host_of(in.rd) != nullptr && n.is_reg() && (op == Dp::Add || op == Dp::Sub) &&
            (m.is_imm() || (m.is_reg() && op == Dp::Add))) {
            const Gp d = *host_of(in.rd);
            const Gp base = n.as<Gp>().r64();
            if (m.is_imm()) {
                const auto offset = static_cast<uint32_t>(m.as<asmjit::Imm>().value());
                const auto disp = std::bit_cast<int32_t>(op == Dp::Add ? offset : 0u - offset);
                if (d.id() == base.id()) a_.add(d, imm(disp)); else a_.lea(d, ptr(base, disp));
            } else if (same(m, d)) {
                a_.add(d, n.as<Gp>());
            } else if (same(n, d)) {
                a_.add(d, m.as<Gp>());
            } else {
                a_.lea(d, ptr(base, m.as<Gp>().r64()));
            }
            end_condition(conditional, skip);
            return true;
        }

        // d op= y, where d starts as x
        Operand x = n;
        Operand y = m;
        if (op == Dp::Rsb || op == Dp::Rsc) {
            std::swap(x, y);
        }
        if (op == Dp::Mov || op == Dp::Mvn) {
            x = m;
            y = Operand();
        }
        const bool commutes = op == Dp::And || op == Dp::Tst || op == Dp::Eor || op == Dp::Teq || op == Dp::Orr ||
                              op == Dp::Add || op == Dp::Cmn || op == Dp::Adc;
        Gp d = test || to_pc ? eax : out_reg(in.rd, eax);
        if (same(y, d)) {
            if (commutes) {
                std::swap(x, y);
            } else {
                d = eax;
            }
        }
        const Gp r = d;
        // AND and OR of a complement: the complement in ecx
        const auto complement = [&] {
            if (y.is_imm()) {
                y = imm(int32_t(~static_cast<uint32_t>(y.as<asmjit::Imm>().value())));
                return;
            }
            if (!same(y, ecx)) {
                a_.emit(Inst::kIdMov, ecx, y);
            }
            a_.not_(ecx);
            y = ecx;
        };
        if (op == Dp::Bic || op == Dp::Orn) {
            complement();
        }
        // CMP and TST need no copy of a first operand that is a register or, against a constant or a register, a word
        const bool compare_in_place = (op == Dp::Cmp || op == Dp::Tst) && (x.is_reg() || (x.is_mem() && !y.is_mem()));
        if (!compare_in_place && !same(x, r)) {
            a_.emit(Inst::kIdMov, r, x);
        }
        Gp tested = r;
        switch (op) {
            case Dp::And: case Dp::Bic: a_.emit(Inst::kIdAnd, r, y); break;
            case Dp::Tst:
                if (compare_in_place && x.is_reg() && y.is_reg() && !x.as<Gp>().equals(y.as<Gp>())) {
                    a_.mov(eax, x.as<Gp>());
                    a_.and_(eax, y.as<Gp>());
                } else if (compare_in_place && x.is_reg() && y.is_reg()) {
                    tested = x.as<Gp>();
                } else {
                    if (compare_in_place) {
                        a_.emit(Inst::kIdMov, eax, x);
                    }
                    a_.emit(Inst::kIdAnd, eax, y);
                }
                break;
            case Dp::Eor: case Dp::Teq: a_.emit(Inst::kIdXor, r, y); break;
            case Dp::Orr: case Dp::Orn: a_.emit(Inst::kIdOr, r, y); break;
            case Dp::Mov: break;
            case Dp::Mvn: a_.not_(r); break;
            case Dp::Add: case Dp::Cmn: a_.emit(Inst::kIdAdd, r, y); break;
            case Dp::Sub: case Dp::Rsb: a_.emit(Inst::kIdSub, r, y); break;
            case Dp::Cmp: a_.emit(Inst::kIdCmp, compare_in_place ? x : Operand(r), y); break;
            case Dp::Adc:
                borrow_in();
                a_.cmc();
                a_.emit(Inst::kIdAdc, r, y);
                break;
            case Dp::Sbc: case Dp::Rsc:
                borrow_in();
                a_.emit(Inst::kIdSbb, r, y);
                break;
        }
        if (to_pc) {
            exit_bx();
            *ended = true;
            if (conditional) {
                a_.bind(skip);
                exit_to(next_, b_.thumb());
            }
            return true;
        }
        const bool adds = op == Dp::Add || op == Dp::Cmn || op == Dp::Adc;
        if (flags && !logical && adds) {
            a_.cmc();
        }
        if (!test) {
            commit(in.rd, r);  // (leaves the host's flags)
        }
        if (flags) {
            if (logical) {
                logical_flags(tested, carry);
            } else {
                arith_flags();
            }
        }
        end_condition(conditional, skip);
        return true;
    }

    // The ones that read only core registers other than the PC (they read s.r[] directly) and set no flags.
    bool simple(const Insn& in, Simple op) {
        bool uses_n = false, uses_m = false, uses_a = false;
        switch (op) {
            case Simple::Movw: case Simple::Movt: case Simple::Bfc: break;
            case Simple::Mul: uses_n = uses_m = true; break;
            case Simple::Mla: case Simple::Mls: case Simple::Umull: case Simple::Umlal: case Simple::Smull:
            case Simple::Smlal:
                uses_n = uses_m = uses_a = true;
                break;
            case Simple::Clz: case Simple::Rev: case Simple::Rev16: case Simple::Revsh: case Simple::Rbit:
            case Simple::Uxtb: case Simple::Uxth: case Simple::Sxtb: case Simple::Sxth:
                uses_m = true;
                break;
            case Simple::Ubfx: case Simple::Sbfx: case Simple::Bfi: uses_n = true; break;
        }
        if (in.rd == 15 || in.has(flag::kS) || in.has(flag::kSOutsideIt) || (uses_n && in.rn == 15) ||
            (uses_m && in.rm == 15) || (uses_a && in.ra == 15)) {
            return false;
        }
        const uint32_t lsb = in.imm2 & 0xFF;
        const uint32_t field = in.imm2 >> 8;
        if ((op == Simple::Ubfx || op == Simple::Sbfx || op == Simple::Bfi || op == Simple::Bfc) &&
            (lsb >= 32 || field == 0 || field > 32)) {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        const Gp r = out_reg(in.rd, eax);
        switch (op) {
            case Simple::Movw:
                a_.mov(r, imm(in.imm));
                commit(in.rd, r);
                break;
            case Simple::Movt:
                load(eax, in.rd);
                a_.movzx(eax, ax);
                a_.or_(eax, imm(int32_t(in.imm << 16)));
                commit(in.rd, eax);
                break;
            case Simple::Mul: case Simple::Mla: case Simple::Mls:
                load(ecx, in.rn);
                a_.emit(Inst::kIdImul, ecx, operand(in.rm, 0));
                if (op == Simple::Mla) {
                    a_.emit(Inst::kIdAdd, ecx, operand(in.ra, 0));
                } else if (op == Simple::Mls) {
                    load(eax, in.ra);
                    a_.sub(eax, ecx);
                    a_.mov(ecx, eax);
                }
                commit(in.rd, ecx);
                break;
            case Simple::Umull: case Simple::Umlal: case Simple::Smull: case Simple::Smlal: {  // RdLo = ra, RdHi = rd
                const bool is_signed = op == Simple::Smull || op == Simple::Smlal;
                if (is_signed) {
                    a_.emit(Inst::kIdMovsxd, rax, operand(in.rn, 0));
                    a_.emit(Inst::kIdMovsxd, rcx, operand(in.rm, 0));
                } else {
                    load(eax, in.rn);
                    load(ecx, in.rm);
                }
                a_.imul(rax, rcx);
                if (op == Simple::Umlal || op == Simple::Smlal) {
                    load(ecx, in.rd);
                    load(edx, in.ra);
                    a_.shl(rcx, imm(32));
                    a_.or_(rcx, rdx);
                    a_.add(rax, rcx);
                }
                commit(in.ra, eax);
                a_.shr(rax, imm(32));
                commit(in.rd, eax);
                break;
            }
            case Simple::Clz:
                a_.emit(Inst::kIdLzcnt, eax, operand(in.rm, 0));
                commit(in.rd, eax);
                break;
            case Simple::Rev: case Simple::Rev16: case Simple::Revsh:
                load(eax, in.rm);
                a_.bswap(eax);
                if (op == Simple::Rev16) a_.ror(eax, imm(16));
                if (op == Simple::Revsh) a_.sar(eax, imm(16));
                commit(in.rd, eax);
                break;
            case Simple::Rbit:  // the bytes, then the bits of each, by halves
                load(eax, in.rm);
                a_.bswap(eax);
                for (const auto& [mask, n] :
                     {std::pair{0x0F0F0F0F, 4}, std::pair{0x33333333, 2}, std::pair{0x55555555, 1}}) {
                    a_.mov(ecx, eax);
                    a_.shr(ecx, imm(n));
                    a_.and_(ecx, imm(mask));
                    a_.and_(eax, imm(mask));
                    a_.shl(eax, imm(n));
                    a_.or_(eax, ecx);
                }
                commit(in.rd, eax);
                break;
            case Simple::Uxtb: case Simple::Uxth: case Simple::Sxtb: case Simple::Sxth: {
                // rotate, extend, and add rn if there is one
                Gp m = in_reg(in.rm, ecx);
                if (const uint32_t rot = in.shift_n & 31u; rot != 0) {
                    a_.rorx(ecx, m, imm(rot));
                    m = ecx;
                }
                const Gp to = in.rn == 15 ? r : eax;
                if (op == Simple::Uxtb) a_.movzx(to, m.r8());
                else if (op == Simple::Uxth) a_.movzx(to, m.r16());
                else if (op == Simple::Sxtb) a_.movsx(to, m.r8());
                else a_.movsx(to, m.r16());
                if (in.rn != 15) {
                    a_.emit(Inst::kIdAdd, eax, operand(in.rn, 0));
                }
                commit(in.rd, to);
                break;
            }
            case Simple::Ubfx: case Simple::Sbfx: {
                const uint32_t width = std::min(field, 32 - lsb);
                load(eax, in.rn);
                if (op == Simple::Ubfx) {
                    if (lsb != 0) a_.shr(eax, imm(lsb));
                    if (lsb + width < 32) a_.and_(eax, imm((1u << width) - 1));
                } else {
                    if (lsb + width < 32) a_.shl(eax, imm(32 - lsb - width));
                    if (width < 32) a_.sar(eax, imm(32 - width));
                }
                commit(in.rd, eax);
                break;
            }
            case Simple::Bfc: case Simple::Bfi: {
                const uint32_t mask = (field >= 32 ? 0xFFFFFFFFu : (1u << field) - 1) << lsb;
                if (op == Simple::Bfi) {
                    load(ecx, in.rn);
                    if (lsb != 0) a_.shl(ecx, imm(lsb));
                    a_.and_(ecx, imm(int32_t(mask)));
                }
                load(eax, in.rd);
                a_.and_(eax, imm(int32_t(~mask)));
                if (op == Simple::Bfi) a_.or_(eax, ecx);
                commit(in.rd, eax);
                break;
            }
        }
        end_condition(conditional, skip);
        return true;
    }

    // -------------------------------------------------------------------------------------- loads and stores

    // The host address of `bytes` at the guest address in eax -- `aligned` (a power of two) and all on one page the
    // software TLB holds for this access -- as rcx + rax; else to `slow`, nothing done. Leaves eax the address's
    // offset in its page; what `before_offset` emits runs with the whole address still there, when nothing can fail.
    template <class Before>
    void host_address(bool load_access, uint32_t bytes, uint32_t aligned, const Label& slow, Before&& before_offset) {
        const int32_t kind = load_access ? kSoftRead : kSoftWrite;
        if (bytes > aligned) {
            a_.mov(edx, eax);
            a_.and_(edx, imm(0xFFF));
            a_.cmp(edx, imm(0x1000 - bytes));
            a_.ja(slow);
        }
        a_.mov(ecx, eax);
        a_.shr(ecx, imm(8));
        a_.and_(ecx, imm((kSoftEntries - 1) << 4));  // the entry, sixteen bytes each
        a_.mov(edx, eax);
        a_.and_(edx, imm(int32_t(0xFFFFF000u | (aligned - 1))));
        a_.cmp(edx, dword_ptr(kSoft, rcx, 0, kind + kEntryTag));
        a_.jne(slow);
        if (!load_access) {  // a store may clear another core's monitor
            a_.mov(rdx, ctx64(kCtxMonitors));
            a_.cmp(dword_ptr(rdx), imm(0));
            a_.jne(slow);
        }
        a_.mov(rcx, qword_ptr(kSoft, rcx, 0, kind + kEntryHost));
        before_offset();
        a_.and_(eax, imm(0xFFF));
    }
    static_assert(sizeof(SoftTlbEntry) == 16);

    // `base` plus or minus the offset of `in` (an immediate, or a register shifted left) into eax
    void offset_address(const Insn& in) {
        const uint32_t pc = pc_value(in);
        const bool up = in.has(flag::kU);
        if (in.has(flag::kImm)) {
            const uint32_t offset = up ? in.imm : 0u - in.imm;
            if (in.rn == 15) {
                a_.mov(eax, imm(pc + offset));
            } else if (const Gp* h = host_of(in.rn)) {
                a_.lea(eax, ptr(h->r64(), std::bit_cast<int32_t>(offset)));
            } else {
                load(eax, in.rn);
                if (offset != 0) a_.add(eax, imm(int32_t(offset)));
            }
            return;
        }
        const uint32_t n = in.shift_n & 31u;
        const Gp* rn = host_of(in.rn);
        const Gp* rm = host_of(in.rm);
        if (up && rn && rm && n < 4) {
            a_.lea(eax, ptr(rn->r64(), rm->r64(), n));
            return;
        }
        load(ecx, in.rm);
        if (n != 0) a_.shl(ecx, imm(n));
        load(eax, in.rn, pc);
        if (up) a_.add(eax, ecx); else a_.sub(eax, ecx);
    }
    // the same added to the base register itself (post-indexed)
    void step_base(const Insn& in) {
        const bool up = in.has(flag::kU);
        const Operand base = operand(in.rn, 0);
        if (in.has(flag::kImm)) {
            a_.emit(up ? Inst::kIdAdd : Inst::kIdSub, base, imm(int32_t(in.imm)));
            return;
        }
        load(edx, in.rm);
        if (const uint32_t n = in.shift_n & 31u; n != 0) a_.shl(edx, imm(n));
        a_.emit(up ? Inst::kIdAdd : Inst::kIdSub, base, edx);
    }

    bool single_transfer(const Insn& in, Single op, bool* ended) {
        bool is_load = true;
        unsigned size = 4;
        switch (op) {
            case Single::Ldr: break;
            case Single::Ldrb: case Single::Ldrsb: size = 1; break;
            case Single::Ldrh: case Single::Ldrsh: size = 2; break;
            case Single::Str: is_load = false; break;
            case Single::Strb: is_load = false; size = 1; break;
            case Single::Strh: is_load = false; size = 2; break;
        }
        const bool writeback = in.has(flag::kW) && in.rn != 15;
        const bool to_pc = in.rd == 15;
        if (in.has(flag::kUser) || (to_pc && (op != Single::Ldr || !last_)) || (writeback && in.rn == in.rd)) {
            return false;
        }
        if (!in.has(flag::kImm) && (in.rm == 15 || in.shift_type != kLsl)) {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        if (const auto constant = literal(in, op); constant && !to_pc) {
            if (const Gp* h = host_of(in.rd)) {
                a_.mov(*h, imm(*constant));
            } else {
                a_.mov(reg_mem(in.rd), imm(int32_t(*constant)));
            }
            end_condition(conditional, skip);
            return true;
        }
        const Label done = a_.new_label();
        const Label slow = slow_path(done);
        const bool pre = in.has(flag::kP);
        if (!to_pc && !(is_load && pre && writeback)) {
            slow_.back().device = op;
        }
        if (pre) {
            offset_address(in);
        } else {
            load(eax, in.rn, pc_value(in));
        }
        host_address(is_load, size, size, slow, [&] {
            // a store's value is the base as it was, when they are the same register
            if (writeback && is_load) {
                if (pre) commit(in.rn, eax); else step_base(in);
            }
            if (writeback && !is_load && pre) {
                a_.mov(esi, eax);
            }
        });
        const Mem at = ptr(rcx, rax);
        if (is_load) {
            const Gp v = to_pc ? eax : out_reg(in.rd, eax);
            switch (op) {
                case Single::Ldr: a_.mov(v, at); break;
                case Single::Ldrb: a_.movzx(v, byte_ptr(rcx, rax)); break;
                case Single::Ldrh: a_.movzx(v, word_ptr(rcx, rax)); break;
                case Single::Ldrsb: a_.movsx(v, byte_ptr(rcx, rax)); break;
                case Single::Ldrsh: a_.movsx(v, word_ptr(rcx, rax)); break;
                case Single::Str: case Single::Strb: case Single::Strh: break;
            }
            if (to_pc) {
                exit_bx();
                a_.bind(done);  // the helper's load of the next instruction's own address
                leave_at(next_);
                if (conditional) {
                    a_.bind(skip);
                    exit_to(next_, b_.thumb());
                }
                *ended = true;
                return true;
            }
            commit(in.rd, v);
        } else {
            const Gp v = in_reg(in.rd, edx);
            if (size == 4) a_.mov(at, v);
            else if (size == 2) a_.mov(at, v.r16());
            else a_.mov(at, v.r8());
            if (writeback) {
                if (pre) commit(in.rn, esi); else step_base(in);
            }
        }
        a_.bind(done);
        end_condition(conditional, skip);
        return true;
    }

    // Out of line: the transfer `in`, whose address is in eax, to `done` if it was a device's register.
    void device_access(const Insn& in, Single op, const Label& done) {
        uint32_t size = 4;
        bool is_load = true;
        switch (op) {
            case Single::Ldr: break;
            case Single::Ldrb: case Single::Ldrsb: size = 1; break;
            case Single::Ldrh: case Single::Ldrsh: size = 2; break;
            case Single::Str: is_load = false; break;
            case Single::Strb: is_load = false; size = 1; break;
            case Single::Strh: is_load = false; size = 2; break;
        }
        const Label not_device = a_.new_label();
        if (!is_load) load(esi, in.rd);
        call_quick(is_load ? Quick::Load : Quick::Store, size, not_device);
        const bool writeback = in.has(flag::kW) && in.rn != 15;
        if (writeback) {
            if (in.has(flag::kP)) commit(in.rn, eax); else step_base(in);
        }
        if (is_load) {
            if (op == Single::Ldrsb) a_.movsx(eax, al);
            if (op == Single::Ldrsh) a_.movsx(eax, ax);
            commit(in.rd, eax);
        }
        a_.cmp(ctx32(kCtxLeave), imm(0));
        a_.je(done);
        leave_at(next_);
        a_.bind(not_device);
    }

    // The quick helper on the address in eax (a store's value in esi): its result in eax, or to `refused`.
    void call_quick(Quick kind, uint32_t size, const Label& refused) {
        a_.mov(edx, imm(size | (uint32_t(kind) << 8) | ((b_.count() - k_) << 16)));
        a_.mov(ecx, imm(next_));
        a_.call(imm(uint64_t(reinterpret_cast<uintptr_t>(stubs_.quick))));
        a_.je(refused);
    }

    // LDREX, STREX and SEV, which end their blocks.
    bool synchronise(const Insn& in, Quick kind, uint32_t size) {
        const bool event = kind == Quick::SendEvent;
        if (!event && (in.rn == 15 || in.rd == 15 || (kind == Quick::StoreExclusive && in.rm == 15))) {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        const Label done = a_.new_label();
        const Label slow = slow_path(done);
        if (!event) {
            load(eax, in.rn);
            if (in.imm != 0) a_.add(eax, imm(int32_t(in.imm)));
        }
        if (kind == Quick::StoreExclusive) {
            load(esi, in.rm);
        }
        call_quick(kind, size, slow);
        if (!event) {
            commit(in.rd, eax);
        }
        a_.cmp(ctx32(kCtxLeave), imm(0));
        a_.je(done);
        leave_at(next_);
        a_.bind(done);
        end_condition(conditional, skip);
        return true;
    }

    // MCR to the cache and barrier operations that have nothing to do here (cp15_write).
    bool mcr(const Insn& in) {
        static constexpr uint32_t kNothing[] = {
            cp15(0, 7, 1, 0),  cp15(0, 7, 5, 0),  cp15(0, 7, 5, 1),  cp15(0, 7, 1, 6),  cp15(0, 7, 5, 6),
            cp15(0, 7, 5, 7),  cp15(0, 7, 6, 1),  cp15(0, 7, 6, 2),  cp15(0, 7, 10, 1), cp15(0, 7, 10, 2),
            cp15(0, 7, 11, 1), cp15(0, 7, 14, 1), cp15(0, 7, 14, 2), cp15(0, 7, 5, 4),  cp15(0, 7, 10, 4),
            cp15(0, 7, 10, 5)};
        if (((in.imm >> 16) & 0xF) != 15 || std::ranges::find(kNothing, in.imm & 0xFFFF) == std::end(kNothing)) {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        const Label done = a_.new_label();
        if_user(slow_path(done));
        a_.bind(done);
        end_condition(conditional, skip);
        return true;
    }

    // UADD8, USUB8: a byte's GE bit is its carry (no borrow).
    bool parallel(const Insn& in) {
        constexpr uint32_t kUadd8 = 3 * 6 + 4;
        constexpr uint32_t kUsub8 = 3 * 6 + 5;
        if ((in.sub != kUadd8 && in.sub != kUsub8) || in.rd == 15 || in.rn == 15 || in.rm == 15) {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        a_.movd(xmm0, in_reg(in.rn, eax));
        a_.movd(xmm1, in_reg(in.rm, eax));
        a_.movdqa(xmm2, xmm0);
        if (in.sub == kUadd8) {
            a_.paddb(xmm2, xmm1);
            a_.movdqa(xmm3, xmm2);  // carried: the sum is below an operand
            a_.pmaxub(xmm3, xmm0);
            a_.pcmpeqb(xmm3, xmm2);
        } else {
            a_.psubb(xmm2, xmm1);
            a_.pmaxub(xmm1, xmm0);  // no borrow: n >= m
            a_.pcmpeqb(xmm1, xmm0);
            a_.movdqa(xmm3, xmm1);
        }
        a_.pmovmskb(eax, xmm3);
        a_.and_(eax, imm(0xF));
        if (in.sub == kUadd8) {
            a_.xor_(eax, imm(0xF));
        }
        a_.shl(eax, imm(16));
        a_.mov(ecx, dword_ptr(kState, kStateCpsr));
        a_.and_(ecx, imm(int32_t(~kCpsrGe)));
        a_.or_(ecx, eax);
        a_.mov(dword_ptr(kState, kStateCpsr), ecx);
        a_.movd(eax, xmm2);
        commit(in.rd, eax);
        end_condition(conditional, skip);
        return true;
    }

    bool sel(const Insn& in) {
        if (in.rd == 15 || in.rn == 15 || in.rm == 15) {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        a_.mov(ecx, dword_ptr(kState, kStateCpsr));
        a_.shr(ecx, imm(16));
        a_.mov(edx, imm(0x01010101));
        a_.pdep(ecx, ecx, edx);  // a byte of ones for each GE bit
        a_.imul(ecx, ecx, imm(0xFF));
        load(eax, in.rn);
        load(edx, in.rm);
        a_.xor_(eax, edx);
        a_.and_(eax, ecx);
        a_.xor_(eax, edx);
        commit(in.rd, eax);
        end_condition(conditional, skip);
        return true;
    }

    // What a load from the pc loads, when it is on the block's own page: the page is memory (it was decoded from), a
    // page that can be run can be read, and a write to it drops the block.
    std::optional<uint32_t> literal(const Insn& in, Single op) const {
        if (!page_ || op != Single::Ldr || in.rn != 15 || !in.has(flag::kImm) || !in.has(flag::kP) ||
            in.has(flag::kW)) {
            return std::nullopt;
        }
        const uint32_t base = pc_value(in);
        const uint32_t at = in.has(flag::kU) ? base + in.imm : base - in.imm;
        if ((at >> 12) != (b_.va() >> 12) || (at & 3) != 0) {
            return std::nullopt;
        }
        uint32_t v = 0;
        std::memcpy(&v, page_ + (at & 0xFFF), 4);
        return v;
    }

    bool dual_transfer(const Insn& in, bool is_load) {
        const bool writeback = in.has(flag::kW) && in.rn != 15;
        if (in.rd == 15 || in.ra == 15 || (!in.has(flag::kImm) && (in.rm == 15 || in.shift_type != kLsl))) {
            return false;
        }
        // (the interpreter writes the base first and the second register last)
        if (writeback && (in.rn == in.rd || in.rn == in.ra || (!in.has(flag::kImm) && !in.has(flag::kP)))) {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        const Label done = a_.new_label();
        const Label slow = slow_path(done);
        const bool pre = in.has(flag::kP);
        if (pre) {
            offset_address(in);
        } else {
            load(eax, in.rn, pc_value(in));
        }
        host_address(is_load, 8, 4, slow, [&] {
            if (writeback && pre) {
                a_.mov(esi, eax);
            }
        });
        if (is_load) {
            a_.mov(rdx, ptr(rcx, rax));
            if (writeback) {
                if (pre) commit(in.rn, esi); else step_base(in);
            }
            commit(in.rd, edx);
            a_.shr(rdx, imm(32));
            commit(in.ra, edx);
        } else {
            a_.mov(dword_ptr(rcx, rax), in_reg(in.rd, edx));
            a_.mov(dword_ptr(rcx, rax, 0, 4), in_reg(in.ra, edx));
            if (writeback) {
                if (pre) commit(in.rn, esi); else step_base(in);
            }
        }
        a_.bind(done);
        end_condition(conditional, skip);
        return true;
    }

    // LDM/STM (PUSH/POP) on one page of memory the software TLB holds; otherwise the helper. A load of the PC is the
    // block's end (an LDM with the PC ends blocks), through BXWritePC.
    bool block_transfer(const Insn& in, bool is_load, bool* ended) {
        const uint32_t list = in.reglist;
        const bool loads_pc = is_load && (list & 0x8000) != 0;
        if (in.has(flag::kUser) || in.has(flag::kReturn) || in.rn == 15 || list == 0 || (loads_pc && !last_)) {
            return false;
        }
        const auto count = static_cast<uint32_t>(std::popcount(list));
        const bool p = in.has(flag::kP);
        const bool u = in.has(flag::kU);
        // the first address and the new base, from the base
        const int32_t first = u ? (p ? 4 : 0) : (p ? -int32_t(4 * count) : -int32_t(4 * count) + 4);
        const int32_t delta = u ? int32_t(4 * count) : -int32_t(4 * count);

        Label skip;
        const bool conditional = condition(in, &skip);
        const Label done = a_.new_label();
        const Label slow = slow_path(done);
        load(esi, in.rn);
        a_.lea(eax, ptr(rsi, first));
        host_address(is_load, 4 * count, 4, slow, [] {});
        a_.add(rcx, rax);
        const bool base_in_list = (list & (1u << in.rn)) != 0;
        const auto write_base = [&] {
            a_.lea(edx, ptr(rsi, delta));
            commit(in.rn, edx);
        };
        if (is_load && in.has(flag::kW) && !base_in_list) {
            write_base();
        }
        int32_t at = 0;
        for (unsigned i = 0; i < 16; ++i) {
            if ((list & (1u << i)) == 0) {
                continue;
            }
            const Mem word = dword_ptr(rcx, at);
            // two neighbours that both live in the CpuState go as one
            if (i < 14 && (list & (2u << i)) != 0 && !host_of(i) && !host_of(i + 1) &&
                (is_load || (i != in.rn && i + 1 != in.rn))) {
                const Mem pair = qword_ptr(kState, kStateR + int32_t(4 * i));
                if (is_load) {
                    a_.mov(rdx, qword_ptr(rcx, at));
                    a_.mov(pair, rdx);
                } else {
                    a_.mov(rdx, pair);
                    a_.mov(qword_ptr(rcx, at), rdx);
                }
                at += 8;
                ++i;
                continue;
            }
            if (is_load) {
                const Gp v = i == 15 ? eax : out_reg(i, edx);
                a_.mov(v, word);
                if (i != 15) {
                    commit(i, v);
                }
            } else if (i == 15) {
                a_.mov(word, imm(int32_t(pc_ + (b_.thumb() ? 4u : 8u))));
            } else {
                a_.mov(word, i == in.rn ? esi : in_reg(i, edx));
            }
            at += 4;
        }
        if (!is_load && in.has(flag::kW)) {
            write_base();
        }
        if (loads_pc) {
            exit_bx();
            a_.bind(done);
            leave_at(next_);
            if (conditional) {
                a_.bind(skip);
                exit_to(next_, b_.thumb());
            }
            *ended = true;
            return true;
        }
        a_.bind(done);
        end_condition(conditional, skip);
        return true;
    }

    // ------------------------------------------------------------------------------------------- the CPSR and CP15

    // to `to` in User mode
    void if_user(const Label& to) {
        a_.mov(ecx, dword_ptr(kState, kStateCpsr));
        a_.and_(ecx, imm(kCpsrMode));
        a_.cmp(ecx, imm(uint32_t(Mode::Usr)));
        a_.je(to);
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
            if_user(slow_path(done));
        }
        const Gp r = out_reg(in.rd, eax);
        a_.mov(r, dword_ptr(kState, offset));
        commit(in.rd, r);
        a_.bind(done);
        end_condition(conditional, skip);
        return true;
    }

    // MRS of the CPSR: the execution state bits read as zero.
    bool mrs(const Insn& in) {
        if (in.has(flag::kSpsr) || in.rd == 15) {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        a_.mov(eax, flags_mem());
        a_.xor_(eax, imm(kFlagNotC));
        a_.mov(ecx, imm(kFlagMask));
        a_.pext(eax, eax, ecx);
        a_.shl(eax, imm(28));
        a_.mov(ecx, dword_ptr(kState, kStateCpsr));
        a_.and_(ecx, imm(0x08FF03DF));
        a_.or_(eax, ecx);
        commit(in.rd, eax);
        end_condition(conditional, skip);
        return true;
    }

    // MSR to the CPSR's c, s and f fields in a privileged mode that it leaves as it is -- what masking and unmasking
    // interrupts are. It ends its block: a write that clears I or F while an interrupt input is high returns to the
    // engine loop, which takes it; any other chains. A mode change, User mode, the x field: the helper.
    bool msr(const Insn& in) {
        const uint32_t fields = in.imm2;
        if (in.has(flag::kSpsr) || (fields & ~0xDu) != 0 || (!in.has(flag::kImm) && in.rn == 15)) {
            return false;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        const Label to_loop = a_.new_label();
        const Label slow = slow_path(to_loop);
        if (in.has(flag::kImm)) {
            a_.mov(esi, imm(in.imm));
        } else {
            load(esi, in.rn);
        }
        if_user(slow);
        if (fields & 1) {
            a_.mov(edx, esi);
            a_.and_(edx, imm(kCpsrMode));
            a_.cmp(edx, ecx);
            a_.jne(slow);
        }
        if (fields & 8) {
            a_.mov(eax, esi);
            a_.shr(eax, imm(28));
            a_.mov(ecx, imm(kFlagMask));
            a_.pdep(eax, eax, ecx);
            a_.xor_(eax, imm(kFlagNotC));
            a_.mov(flags_mem(), eax);
        }
        const uint32_t mask = ((fields & 8) ? kCpsrQ : 0u) | ((fields & 4) ? kCpsrGe : 0u) |
                              ((fields & 1) ? (kCpsrI | kCpsrF) : 0u);
        a_.mov(eax, dword_ptr(kState, kStateCpsr));
        a_.mov(ecx, eax);
        a_.and_(ecx, imm(int32_t(~mask)));
        a_.and_(esi, imm(int32_t(mask)));
        a_.or_(ecx, esi);
        a_.mov(dword_ptr(kState, kStateCpsr), ecx);
        a_.not_(ecx);
        a_.and_(ecx, eax);
        const Label go_on = a_.new_label();
        a_.test(ecx, imm(kCpsrI | kCpsrF));
        a_.jz(go_on);
        for (const int32_t input : {kCtxIrq, kCtxFiq}) {
            a_.mov(rdx, ctx64(input));
            a_.cmp(byte_ptr(rdx), imm(0));
            a_.jne(to_loop);
        }
        a_.bind(go_on);
        if (conditional) {
            a_.bind(skip);
        }
        exit_to(next_, b_.thumb());
        a_.bind(to_loop);
        leave_at(next_);
        return true;
    }

    // ------------------------------------------------------------------------------------------------ branches

    // The block's last instruction, a branch: its exits.
    bool branch(const Insn& in, Branch op) {
        const bool thumb = b_.thumb();
        const auto link_register = [&](uint32_t v) {
            a_.mov(reg_mem(14), imm(int32_t(v)));
        };
        switch (op) {
            case Branch::B: case Branch::Bl: {
                const uint32_t target = pc_ + (thumb ? 4u : 8u) + in.imm;
                if (op == Branch::B && in.cond < 0xE) {
                    jump_if(in.cond, new_link(target, thumb), true);
                    note_jump();
                    exit_to(next_, thumb);
                    return true;
                }
                Label skip;
                const bool conditional = condition(in, &skip);
                if (op == Branch::Bl) {
                    link_register(thumb ? (pc_ + in.length) | 1u : pc_ + 4);
                }
                exit_to(target, thumb);
                if (conditional) {
                    a_.bind(skip);
                    exit_to(next_, thumb);
                }
                return true;
            }
            case Branch::BlxImm: {
                if (in.cond < 0xE) {
                    return false;
                }
                if (thumb) {
                    link_register((pc_ + 4) | 1u);
                    a_.and_(dword_ptr(kState, kStateCpsr), imm(int32_t(~kCpsrT)));
                    exit_to(((pc_ + 4) & ~3u) + in.imm, false);
                } else {
                    link_register(pc_ + 4);
                    a_.or_(dword_ptr(kState, kStateCpsr), imm(int32_t(kCpsrT)));
                    exit_to(pc_ + 8 + in.imm, true);
                }
                return true;
            }
            case Branch::Bx: case Branch::BlxReg: {
                if (in.rm == 15) {
                    return false;
                }
                Label skip;
                const bool conditional = condition(in, &skip);
                load(eax, in.rm);
                if (op == Branch::BlxReg) {
                    link_register(thumb ? (pc_ + 2) | 1u : pc_ + 4);
                }
                exit_bx();
                if (conditional) {
                    a_.bind(skip);
                    exit_to(next_, thumb);
                }
                return true;
            }
            case Branch::Cbz: case Branch::Cbnz: {
                const Gp r = in_reg(in.rn, eax);
                a_.test(r, r);
                a_.long_().j(op == Branch::Cbz ? CondCode::kZ : CondCode::kNZ, new_link(pc_ + 4 + in.imm, true));
                note_jump();
                exit_to(next_, true);
                return true;
            }
        }
        return false;
    }

    // ----------------------------------------------------------------------------------------------------- VFP

    // `body` emits the native form, jumping to its `slow` argument where the helper must run the instruction instead;
    // the instruction runs only when Context::vfp has `gate_bit` set.
    template <class Body>
    bool vfp_guarded(const Insn& in, uint32_t gate_bit, Body&& body) {
        Label skip;
        const bool conditional = condition(in, &skip);
        const Label done = a_.new_label();
        const Label slow = slow_path(done);
        a_.test(byte_ptr(kState, context_ + kCtxVfp), imm(1u << gate_bit));
        a_.jz(slow);
        body(slow);
        a_.bind(done);
        end_condition(conditional, skip);
        return true;
    }

    // VLDR/VSTR.
    bool vfp_single(const Insn& in) {
        const bool is_load = in.op == Op::VLdr;
        const bool dbl = in.has(flag::kDouble);
        return vfp_guarded(in, kVfpEnabledBit, [&](const Label& slow) {
            const uint32_t offset = in.has(flag::kU) ? in.imm : 0u - in.imm;
            if (in.rn == 15) {
                a_.mov(eax, imm((pc_value(in) & ~3u) + offset));
            } else {
                load(eax, in.rn);
                if (offset != 0) a_.add(eax, imm(int32_t(offset)));
            }
            host_address(is_load, dbl ? 8 : 4, 4, slow, [] {});
            const Gp v = dbl ? rdx : edx;
            const Mem reg = ptr(kState, dbl ? d_offset(in.rd) : s_offset(in.rd));
            if (is_load) {
                a_.mov(v, ptr(rcx, rax));
                a_.mov(reg, v);
            } else {
                a_.mov(v, reg);
                a_.mov(ptr(rcx, rax), v);
            }
        });
    }

    // `bytes` (a multiple of 4) between the memory at rcx and the CpuState at `offset`, through xmm0 and rdx
    void copy(bool to_state, int32_t offset, uint32_t bytes) {
        uint32_t at = 0;
        const auto piece = [&](uint32_t size, const auto& emit) {
            for (; at + size <= bytes; at += size) {
                emit(ptr(rcx, int32_t(at)), ptr(kState, offset + int32_t(at)));
            }
        };
        piece(16, [&](const Mem& memory, const Mem& state) {
            a_.movups(xmm0, to_state ? memory : state);
            a_.movups(to_state ? state : memory, xmm0);
        });
        for (const Gp& v : {rdx, edx}) {
            piece(v.size(), [&](const Mem& memory, const Mem& state) {
                a_.mov(v, to_state ? memory : state);
                a_.mov(to_state ? state : memory, v);
            });
        }
    }

    // VLDM/VSTM (VPUSH/VPOP): the registers are consecutive words of the CpuState, so the transfer is a copy.
    bool vfp_multiple(const Insn& in) {
        if (in.rn == 15) {
            return false;
        }
        const bool dbl = in.has(flag::kDouble);
        const uint32_t bytes = 4u * (dbl ? 2u * in.reglist : in.reglist);
        if (bytes == 0 || (dbl ? in.rd + in.reglist > 32 : in.rd + in.reglist > 32)) {
            return false;
        }
        return vfp_guarded(in, kVfpEnabledBit, [&](const Label& slow) {
            load(esi, in.rn);
            a_.lea(eax, ptr(rsi, in.has(flag::kP) ? -int32_t(in.imm) : 0));
            host_address(in.op == Op::VLdm, bytes, 4, slow, [] {});
            a_.add(rcx, rax);
            copy(in.op == Op::VLdm, dbl ? d_offset(in.rd) : s_offset(in.rd), bytes);
            if (in.has(flag::kW)) {
                a_.lea(eax, ptr(rsi, in.has(flag::kU) ? int32_t(in.imm) : -int32_t(in.imm)));
                commit(in.rn, eax);
            }
        });
    }

    // VMOV between core registers and S or D registers.
    bool vfp_move(const Insn& in) {
        const bool to_core = in.has(flag::kToCore);
        if (in.op == Op::VMovCoreS) {
            if (in.rd == 15) {
                return false;
            }
            return vfp_guarded(in, kVfpEnabledBit, [&](const Label&) {
                if (to_core) {
                    const Gp v = out_reg(in.rd, eax);
                    a_.mov(v, dword_ptr(kState, s_offset(in.rn)));
                    commit(in.rd, v);
                } else {
                    a_.mov(dword_ptr(kState, s_offset(in.rn)), in_reg(in.rd, eax));
                }
            });
        }
        // VMovCoreD, VMovCore2S: two core registers and two words
        if (in.rd == 15 || in.ra == 15 || (to_core && in.rd == in.ra) || (in.op == Op::VMovCore2S && in.rm == 31)) {
            return false;
        }
        const int32_t lo = in.op == Op::VMovCoreD ? d_offset(in.rm) : s_offset(in.rm);
        return vfp_guarded(in, kVfpEnabledBit, [&](const Label&) {
            if (to_core) {
                a_.mov(eax, dword_ptr(kState, lo));
                a_.mov(ecx, dword_ptr(kState, lo + 4));
                commit(in.rd, eax);
                commit(in.ra, ecx);
            } else {
                a_.mov(dword_ptr(kState, lo), in_reg(in.rd, eax));
                a_.mov(dword_ptr(kState, lo + 4), in_reg(in.ra, ecx));
            }
        });
    }

    // The FPSCR |= the flags MXCSR holds (which it keeps: ORing them twice is once). Uses eax and ecx.
    void harvest_fp_flags() {
        a_.stmxcsr(ctx32(kCtxMxcsr));
        a_.mov(eax, ctx32(kCtxMxcsr));
        a_.mov(ecx, eax);
        a_.and_(ecx, imm(1));
        a_.shr(eax, imm(1));
        a_.and_(eax, imm(0x1E));
        a_.or_(eax, ecx);
        a_.or_(dword_ptr(kState, kStateFpscr), eax);
    }

    // VMRS of the FPSCR, to a core register or to the CPSR's N Z C V.
    bool vmrs(const Insn& in) {
        if (in.imm != 1) {
            return false;
        }
        return vfp_guarded(in, kVfpEnabledBit, [&](const Label&) {
            if (in.rd != 15) {
                harvest_fp_flags();
                const Gp v = out_reg(in.rd, eax);
                a_.mov(v, dword_ptr(kState, kStateFpscr));
                commit(in.rd, v);
                return;
            }
            a_.mov(eax, dword_ptr(kState, kStateFpscr));
            a_.shr(eax, imm(28));
            a_.mov(ecx, imm(kFlagMask));
            a_.pdep(eax, eax, ecx);
            a_.xor_(eax, imm(kFlagNotC));
            a_.mov(flags_mem(), eax);
        });
    }

    // To `slow` when the result in `r` is a NaN or of the smallest normal magnitude (see the top). Uses rax, rcx.
    void check_result(const Vec& r, bool dbl, const Label& slow) {
        if (dbl) {
            a_.movq(rax, r);
            a_.add(rax, rax);  // the sign off
            a_.mov(rcx, imm(0xFFE0000000000000ull));
            a_.cmp(rax, rcx);
            a_.ja(slow);
            a_.mov(rcx, imm(0x0020000000000000ull));
            a_.cmp(rax, rcx);
            a_.je(slow);
        } else {
            a_.movd(eax, r);
            a_.add(eax, eax);
            a_.cmp(eax, imm(int32_t(0xFF000000u)));
            a_.ja(slow);
            a_.cmp(eax, imm(0x01000000));
            a_.je(slow);
        }
    }

    bool vfp_data(const Insn& in, Vfp op) {
        const bool dbl = in.has(flag::kDouble);
        const auto mem = [&](unsigned n) {
            return dbl ? qword_ptr(kState, d_offset(n)) : dword_ptr(kState, s_offset(n));
        };
        // the bit-pattern ones depend on nothing in the FPSCR
        switch (op) {
            case Vfp::MovImm:
                return vfp_guarded(in, kVfpEnabledBit, [&](const Label&) {
                    if (dbl) {
                        a_.mov(rax, imm(uint64_t(in.imm) << 32 | in.imm2));
                        a_.mov(mem(in.rd), rax);
                    } else {
                        a_.mov(mem(in.rd), imm(int32_t(in.imm2)));
                    }
                });
            case Vfp::MovReg:
            case Vfp::Abs:
            case Vfp::Neg:
                return vfp_guarded(in, kVfpEnabledBit, [&](const Label&) {
                    const Gp v = dbl ? rax : eax;
                    a_.mov(v, mem(in.rm));
                    if (op == Vfp::Abs) a_.btr(v, imm(dbl ? 63 : 31));
                    if (op == Vfp::Neg) a_.btc(v, imm(dbl ? 63 : 31));
                    a_.mov(mem(in.rd), v);
                });
            case Vfp::Mla: case Vfp::Mls: case Vfp::Nmla: case Vfp::Nmls: case Vfp::Nmul: case Vfp::Mul:
            case Vfp::Add: case Vfp::Sub: case Vfp::Div: case Vfp::Sqrt: case Vfp::Cmp: case Vfp::Cmpe:
            case Vfp::CvtFF: case Vfp::CvtToFloat: case Vfp::CvtToInt:
                break;
        }
        if (op == Vfp::CvtToInt && !in.has(flag::kRoundZero)) {
            return false;
        }
        const auto fetch = [&](const Vec& v, unsigned n) { if (dbl) a_.movsd(v, mem(n)); else a_.movss(v, mem(n)); };
        const auto store = [&](const Vec& v) { if (dbl) a_.movsd(mem(in.rd), v); else a_.movss(mem(in.rd), v); };
        const auto negate = [&](const Vec& v) {  // through rax
            if (dbl) {
                a_.movq(rax, v);
                a_.btc(rax, imm(63));
                a_.movq(v, rax);
            } else {
                a_.movd(eax, v);
                a_.btc(eax, imm(31));
                a_.movd(v, eax);
            }
        };
        return vfp_guarded(in, kVfpNativeBit, [&](const Label& slow) {
            switch (op) {
                case Vfp::Add: case Vfp::Sub: case Vfp::Mul: case Vfp::Div: case Vfp::Nmul: {
                    fetch(xmm0, in.rn);
                    asmjit::InstId id = dbl ? Inst::kIdMulsd : Inst::kIdMulss;
                    if (op == Vfp::Add) id = dbl ? Inst::kIdAddsd : Inst::kIdAddss;
                    if (op == Vfp::Sub) id = dbl ? Inst::kIdSubsd : Inst::kIdSubss;
                    if (op == Vfp::Div) id = dbl ? Inst::kIdDivsd : Inst::kIdDivss;
                    a_.emit(id, xmm0, mem(in.rm));
                    check_result(xmm0, dbl, slow);
                    if (op == Vfp::Nmul) negate(xmm0);
                    store(xmm0);
                    break;
                }
                // the multiply-accumulates round twice, as the A9 does: d + (n * m), never fused
                case Vfp::Mla: case Vfp::Mls: case Vfp::Nmla: case Vfp::Nmls:
                    fetch(xmm0, in.rn);
                    a_.emit(dbl ? Inst::kIdMulsd : Inst::kIdMulss, xmm0, mem(in.rm));
                    check_result(xmm0, dbl, slow);
                    if (op == Vfp::Mls || op == Vfp::Nmla) negate(xmm0);
                    fetch(xmm1, in.rd);
                    if (op == Vfp::Nmla || op == Vfp::Nmls) negate(xmm1);
                    a_.emit(dbl ? Inst::kIdAddsd : Inst::kIdAddss, xmm1, xmm0);
                    check_result(xmm1, dbl, slow);
                    store(xmm1);
                    break;
                case Vfp::Sqrt:
                    fetch(xmm0, in.rm);
                    if (dbl) a_.sqrtsd(xmm0, xmm0); else a_.sqrtss(xmm0, xmm0);
                    check_result(xmm0, dbl, slow);
                    store(xmm0);
                    break;
                case Vfp::Cmp: case Vfp::Cmpe: {
                    fetch(xmm0, in.rd);
                    if (in.has(flag::kCompareZero)) a_.xorps(xmm1, xmm1); else fetch(xmm1, in.rm);
                    asmjit::InstId id = dbl ? Inst::kIdUcomisd : Inst::kIdUcomiss;
                    if (op == Vfp::Cmpe) id = dbl ? Inst::kIdComisd : Inst::kIdComiss;
                    a_.emit(id, xmm0, xmm1);
                    // ZF PF CF: 000 greater, 001 less, 100 equal, 111 unordered; to N Z C V 0010, 1000, 0110, 0011
                    a_.lahf();
                    a_.movzx(eax, ah);
                    a_.mov(ecx, imm(0x45));
                    a_.pext(eax, eax, ecx);
                    a_.shl(eax, imm(2));
                    a_.mov(ecx, imm(0x30060082));
                    a_.shrx(ecx, ecx, eax);
                    a_.shl(ecx, imm(28));
                    a_.mov(eax, dword_ptr(kState, kStateFpscr));
                    a_.and_(eax, imm(0x0FFFFFFF));
                    a_.or_(eax, ecx);
                    a_.mov(dword_ptr(kState, kStateFpscr), eax);
                    break;
                }
                case Vfp::CvtFF:  // flag::kDouble names the source; a NaN's conversion is ARM's
                    if (dbl) {
                        a_.movsd(xmm1, qword_ptr(kState, d_offset(in.rm)));
                        a_.cvtsd2ss(xmm0, xmm1);
                        a_.movd(eax, xmm0);
                        a_.add(eax, eax);
                        a_.cmp(eax, imm(0x01000000));
                        a_.je(slow);
                        a_.movss(dword_ptr(kState, s_offset(in.rd)), xmm0);
                    } else {
                        a_.cvtss2sd(xmm0, dword_ptr(kState, s_offset(in.rm)));
                        a_.movsd(qword_ptr(kState, d_offset(in.rd)), xmm0);
                    }
                    break;
                case Vfp::CvtToFloat: {  // a 32-bit integer in S[rm]: as a 64-bit one, so the unsigned are too
                    const Mem from = dword_ptr(kState, s_offset(in.rm));
                    if (in.has(flag::kUnsigned)) a_.mov(eax, from); else a_.movsxd(rax, from);
                    a_.xorps(xmm0, xmm0);
                    if (dbl) a_.cvtsi2sd(xmm0, rax); else a_.cvtsi2ss(xmm0, rax);
                    store(xmm0);
                    break;
                }
                case Vfp::CvtToInt: {
                    // in range, or the helper saturates: truncation raises Inexact on x86 for some that are not
                    fetch(xmm0, in.rm);
                    const bool is_unsigned = in.has(flag::kUnsigned);
                    const auto bound = [&](double v) {
                        if (dbl) {
                            a_.mov(rax, imm(std::bit_cast<uint64_t>(v)));
                            a_.movq(xmm1, rax);
                            a_.ucomisd(xmm0, xmm1);
                        } else {
                            a_.mov(eax, imm(std::bit_cast<uint32_t>(static_cast<float>(v))));
                            a_.movd(xmm1, eax);
                            a_.ucomiss(xmm0, xmm1);
                        }
                    };
                    bound(is_unsigned ? 4294967296.0 : 2147483648.0);
                    a_.jae(slow);
                    a_.jp(slow);
                    bound(is_unsigned ? -1.0 : -2147483648.0);
                    if (is_unsigned) a_.jbe(slow); else a_.jb(slow);
                    if (dbl) a_.cvttsd2si(rax, xmm0); else a_.cvttss2si(rax, xmm0);
                    a_.mov(dword_ptr(kState, s_offset(in.rd)), eax);
                    break;
                }
                case Vfp::MovImm: case Vfp::MovReg: case Vfp::Abs: case Vfp::Neg:
                    break;
            }
        });
    }

    // ------------------------------------------------------------------------------------------- Advanced SIMD

    // VLDn/VSTn of multiple structures: each element moved where the interpreter moves it, in its order, when the
    // whole transfer is on one page the software TLB holds; else the helper (alignment faults included).
    bool neon_multiple(const Insn& in) {
        if (in.rn == 15) {
            return false;
        }
        const bool is_load = static_cast<NeonOp>(in.sub) == NeonOp::Vld;
        const uint32_t n = in.imm & 0xF, regs = (in.imm >> 4) & 0xF, inc = (in.imm >> 8) & 0xF, align = in.imm >> 16;
        const unsigned esize = in.size;
        const uint32_t bytes = regs * n * 8;
        return vfp_guarded(in, kVfpEnabledBit, [&](const Label& slow) {
            load(esi, in.rn);
            a_.mov(eax, esi);
            if (align > 4) {
                a_.test(eax, imm(align - 1));
                a_.jnz(slow);
            }
            host_address(is_load, bytes, 4, slow, [] {});  // word aligned, so every element is
            a_.add(rcx, rax);
            if (n == 1 && in.rd + regs <= 32) {
                copy(is_load, d_offset(in.rd), bytes);
            } else {
                interleave(in, is_load, n, regs, inc, esize);
            }
            if (in.rm == 13) {
                a_.add(esi, imm(bytes));
                commit(in.rn, esi);
            } else if (in.rm != 15) {
                a_.emit(Inst::kIdAdd, esi, operand(in.rm, 0));
                commit(in.rn, esi);
            }
        });
    }
    void interleave(const Insn& in, bool is_load, uint32_t n, uint32_t regs, uint32_t inc, unsigned esize) {
        int32_t at = 0;
        for (uint32_t r = 0; r < regs; ++r) {
            for (uint32_t e = 0; e < 8 / esize; ++e) {
                for (uint32_t k = 0; k < n; ++k) {
                    const Mem reg = ptr(kState, d_offset((in.rd + r + k * inc) & 31) + int32_t(esize * e));
                    const Mem memory = ptr(rcx, at);
                    const Mem& from = is_load ? memory : reg;
                    const Mem& to = is_load ? reg : memory;
                    switch (esize) {
                        case 1: a_.mov(dl, from); a_.mov(to, dl); break;
                        case 2: a_.mov(dx, from); a_.mov(to, dx); break;
                        case 4: a_.mov(edx, from); a_.mov(to, edx); break;
                        default: a_.mov(rdx, from); a_.mov(to, rdx); break;
                    }
                    at += int32_t(esize);
                }
            }
        }
    }

    // ---- Advanced SIMD data processing: what the firmware seen so far leans on, the rest through the helper

    void load_vector(const Vec& v, unsigned n, bool quad) {
        if (quad) a_.movups(v, ptr(kState, d_offset(n))); else a_.movq(v, qword_ptr(kState, d_offset(n)));
    }
    void store_vector(unsigned n, const Vec& v, bool quad) {
        if (quad) a_.movups(ptr(kState, d_offset(n)), v); else a_.movq(qword_ptr(kState, d_offset(n)), v);
    }
    // rax to one or both halves of D/Q `n`
    void fill_vector(unsigned n, bool quad) {
        a_.mov(qword_ptr(kState, d_offset(n)), rax);
        if (quad) a_.mov(qword_ptr(kState, d_offset(n + 1)), rax);
    }

    bool neon_data(const Insn& in) {
        const bool quad = in.has(flag::kQuad);
        const uint64_t constant = (uint64_t(in.imm2) << 32) | in.imm;
        // d = n op m, on registers
        const auto registers = [&](const auto& op) {
            return vfp_guarded(in, kVfpEnabledBit, [&](const Label&) {
                load_vector(xmm0, in.rn, quad);
                load_vector(xmm1, in.rm, quad);
                op();
                store_vector(in.rd, xmm0, quad);
            });
        };
        const auto fill = [&](uint64_t v) {
            return vfp_guarded(in, kVfpEnabledBit, [&](const Label&) {
                a_.mov(rax, imm(v));
                fill_vector(in.rd, quad);
            });
        };
        const auto replicate = [&](unsigned d) {  // the element in rax, zero-extended
            if (in.size != 8) {
                a_.mov(rcx, imm(~uint64_t(0) / ((uint64_t(1) << (8 * in.size)) - 1)));
                a_.imul(rax, rcx);
            }
            fill_vector(d, quad);
        };
        const auto op = static_cast<NeonOp>(in.sub);
        if (op == NeonOp::VaddF) return neon_float(in, Dp::Add);
        if (op == NeonOp::VsubF) return neon_float(in, Dp::Sub);
        if (op == NeonOp::VmulF) return neon_float(in, Dp::And);
        if (op == NeonOp::Vand) return registers([&] { a_.pand(xmm0, xmm1); });
        if (op == NeonOp::Vorr) return registers([&] { a_.por(xmm0, xmm1); });
        if (op == NeonOp::Veor) return registers([&] { a_.pxor(xmm0, xmm1); });
        if (op == NeonOp::Vbic) return registers([&] { a_.pandn(xmm1, xmm0); a_.movdqa(xmm0, xmm1); });
        if (op == NeonOp::Vadd || op == NeonOp::Vsub) {
            const bool add = op == NeonOp::Vadd;
            return registers([&] {
                switch (in.size) {
                    case 1: a_.emit(add ? Inst::kIdPaddb : Inst::kIdPsubb, xmm0, xmm1); break;
                    case 2: a_.emit(add ? Inst::kIdPaddw : Inst::kIdPsubw, xmm0, xmm1); break;
                    case 4: a_.emit(add ? Inst::kIdPaddd : Inst::kIdPsubd, xmm0, xmm1); break;
                    default: a_.emit(add ? Inst::kIdPaddq : Inst::kIdPsubq, xmm0, xmm1); break;
                }
            });
        }
        if (op == NeonOp::VmovI) return fill(constant);
        if (op == NeonOp::VmvnI) return fill(~constant);
        if (op == NeonOp::VdupCore) {
            if (in.rd == 15) {
                return false;
            }
            return vfp_guarded(in, kVfpEnabledBit, [&](const Label&) {
                load(eax, in.rd);
                if (in.size == 1) a_.movzx(eax, al);
                if (in.size == 2) a_.movzx(eax, ax);
                replicate(in.rn);
            });
        }
        if (op == NeonOp::VdupScalar && in.size <= 4) {
            return vfp_guarded(in, kVfpEnabledBit, [&](const Label&) {
                const int32_t at = d_offset(in.rm) + int32_t(in.size * in.imm);
                if (in.size == 1) a_.movzx(eax, byte_ptr(kState, at));
                else if (in.size == 2) a_.movzx(eax, word_ptr(kState, at));
                else a_.mov(eax, dword_ptr(kState, at));
                replicate(in.rd);
            });
        }
        return false;
    }

    // VADD, VSUB, VMUL.F32 (`op`: Add, Sub, And) by the standard FPSCR value: denormals are zero, a NaN is the default
    // one. In lanes that are zero or well inside the normal range, before and after, x86 does the same and can raise
    // no flag but Inexact; anything else goes to the helper, with the flags the host raised on the way taken back.
    bool neon_float(const Insn& in, Dp op) {
        const bool quad = in.has(flag::kQuad);
        return vfp_guarded(in, kVfpEnabledBit, [&](const Label& slow) {
            const Label good = a_.new_label();
            a_.stmxcsr(ctx32(kCtxMxcsr));
            load_vector(xmm0, in.rn, quad);
            load_vector(xmm1, in.rm, quad);
            a_.movaps(xmm2, xmm0);
            if (op == Dp::Add) a_.addps(xmm2, xmm1);
            else if (op == Dp::Sub) a_.subps(xmm2, xmm1);
            else a_.mulps(xmm2, xmm1);
            a_.pcmpeqd(xmm5, xmm5);  // all ones: minus one
            a_.movdqa(xmm4, xmm5);
            a_.psrld(xmm4, imm(1));
            a_.pand(xmm0, xmm4);
            a_.pand(xmm1, xmm4);
            a_.pand(xmm4, xmm2);  // the three magnitudes
            if (op == Dp::And) {
                // a zero product of two that are not is an underflow: make it look like one, a magnitude of 1
                a_.pxor(xmm6, xmm6);
                a_.movdqa(xmm7, xmm0);
                a_.pminud(xmm7, xmm1);
                a_.pcmpeqd(xmm7, xmm6);      // an operand is zero
                a_.pcmpeqd(xmm6, xmm4);      // the product is
                a_.pandn(xmm7, xmm6);
                a_.psubd(xmm4, xmm7);        // 0 - (-1)
            }
            // less one, unsigned: a zero becomes the largest, and 1 to the smallest normal are below 0x00800000
            a_.paddd(xmm0, xmm5);
            a_.paddd(xmm1, xmm5);
            a_.movdqa(xmm3, xmm4);
            a_.paddd(xmm3, xmm5);
            a_.pminud(xmm0, xmm1);
            a_.pminud(xmm0, xmm3);
            a_.psrld(xmm0, imm(23));
            a_.pxor(xmm6, xmm6);
            a_.pcmpeqd(xmm0, xmm6);
            // and an exponent of all ones, infinity or a NaN, comes out of any that went in
            a_.pslld(xmm5, imm(24));
            a_.psrld(xmm5, imm(1));  // 0x7F800000
            a_.pand(xmm4, xmm5);
            a_.pcmpeqd(xmm4, xmm5);
            a_.por(xmm0, xmm4);
            a_.pmovmskb(eax, xmm0);
            a_.test(eax, eax);
            a_.jz(good);
            a_.ldmxcsr(ctx32(kCtxMxcsr));
            a_.jmp(slow);
            a_.bind(good);
            store_vector(in.rd, xmm2, quad);
        });
    }

    struct Slow {
        Label entry;
        Label done;
        uint32_t k;
        uint32_t pc;
        std::optional<Single> device;  // a transfer to try as a device's register first
    };

    Thrower thrower_;
    asmjit::CodeHolder& code_;
    Assembler a_;
    const Stubs& stubs_;
    int32_t context_;
    Block& b_;
    const uint8_t* page_;
    std::vector<bool> dead_flags_;
    std::vector<Slow> slow_;
    std::vector<Label> link_stubs_;
    Label body_;
    Label checked_;
    uint32_t k_ = 0;
    uint32_t pc_ = 0;
    uint32_t next_ = 0;
    bool last_ = false;
    Eflags eflags_ = Eflags::None;
    bool wrote_flags_ = false;  // the instruction being translated has left eflags_ true of the host's flags
};

using EnterStub = void (*)(CpuState*, SoftTlb*, uint32_t, void*);

}  // namespace

bool host_supported() {
    return __builtin_cpu_supports("bmi2") && __builtin_cpu_supports("lzcnt") && __builtin_cpu_supports("sse4.1");
}

Stubs emit_stubs(sim::jit::CodeMemory& memory, int32_t context_offset) {
    asmjit::CodeHolder code;
    Thrower thrower;
    code.init(asmjit::Environment::host());
    code.set_error_handler(&thrower);
    StubEmitter e(code, context_offset);
    e.run();
    std::byte* const at = install(memory, code);
    if (!at) {
        throw sim::jit::JitError("armv7 jit: no room for the stubs");
    }
    Stubs s;
    s.context_offset = context_offset;
    s.enter = at + code.label_offset_from_base(e.enter);
    s.leave = at + code.label_offset_from_base(e.leave);
    s.leave_by_link = at + code.label_offset_from_base(e.leave_by_link);
    s.step = at + code.label_offset_from_base(e.step_label);
    s.quick = at + code.label_offset_from_base(e.quick_label);
    return s;
}

void emit(asmjit::CodeHolder& code, const Stubs& stubs, Block& block, const uint8_t* page, Offsets* offsets) {
    block.links.reserve(2);  // an instruction leaves two ways at most, and only the last leaves
    Translator t(code, stubs, block, page);
    t.run();
    t.finish(offsets);
    code.set_error_handler(nullptr);
}

void enter(const Stubs& stubs, const Block& block, uint32_t k, Context& ctx) {
    const uint64_t budget = std::min(ctx.budget - ctx.start_cycles, kMaxBudget);
    ctx.end = ctx.start_cycles + budget;
    ctx.lag = ctx.start_cycles - ctx.start_instructions;
    ctx.link = nullptr;
    EnterStub run = nullptr;
    std::memcpy(&run, &stubs.enter, sizeof run);
    if (k == 0) {
        run(ctx.state, *ctx.soft, static_cast<uint32_t>(budget), block.chain.body);
    } else {  // past the block's own charge
        run(ctx.state, *ctx.soft, static_cast<uint32_t>(budget) - (block.count() - k),
            const_cast<std::byte*>(block.code + block.at[k]));
    }
}

}  // namespace sim::armv7::jit

#endif
