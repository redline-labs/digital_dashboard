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
// What an instruction does is semantics.h's to say: an Effect (expressions.h), which shared() makes code of with
// Values (values_x86_64.h). Written here by hand are the exclusives, CP15 and the CPSR, UADD8 and USUB8, and what
// Advanced SIMD does with elements. armv7_engine_diff holds all of it to the interpreter.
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
#include "jit/expressions.h"
#include "jit/values_x86_64.h"

namespace sim::armv7::jit {

namespace {

using namespace x86_64;

constexpr int32_t kStatePc = int32_t(offsetof(CpuState, pc));
constexpr int32_t kStateCycles = int32_t(offsetof(CpuState, cycles));
constexpr int32_t kStateInstructions = int32_t(offsetof(CpuState, instructions));
constexpr int32_t kSoftRead = int32_t(offsetof(SoftTlb, read));
constexpr int32_t kSoftWrite = int32_t(offsetof(SoftTlb, write));
constexpr int32_t kSoftExec = int32_t(offsetof(SoftTlb, exec));
constexpr int32_t kEntryTag = int32_t(offsetof(SoftTlbEntry, tag));
constexpr int32_t kEntryPhys = int32_t(offsetof(SoftTlbEntry, phys));
constexpr int32_t kEntryHost = int32_t(offsetof(SoftTlbEntry, host));

// ...which in this order are V C Z N: PEXT and PDEP turn them into CPSR[31:28] and back
constexpr uint32_t kFlagMask = kFlagV | kFlagNotC | kFlagZ | kFlagN;

constexpr uint32_t kMxcsrDefault = 0x1F80;
constexpr uint64_t kMaxBudget = uint64_t(1) << 30;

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
constexpr CondCode host_cond(uint32_t cond) {
    static constexpr CondCode kCodes[] = {
        CondCode::kZ,  CondCode::kNZ, CondCode::kAE, CondCode::kB,  CondCode::kS, CondCode::kNS, CondCode::kO,
        CondCode::kNO, CondCode::kA,  CondCode::kBE, CondCode::kGE, CondCode::kL, CondCode::kG,  CondCode::kLE};
    return kCodes[cond];
}

// ...which is semantics::condition(), for every one of them and all flags.
constexpr bool conditions_agree() {
    struct Flags {  // numbers, as in the interpreter
        bool n, z, c, v;
        constexpr bool minus() const { return n; }
        constexpr bool nought() const { return z; }
        constexpr bool carry() const { return c; }
        constexpr bool overflow() const { return v; }
        static constexpr bool known(bool f) { return f; }
        static constexpr bool is(bool f, bool what) { return f == what; }
        static constexpr bool both(bool f, bool g) { return f && g; }
        static constexpr bool same(bool f, bool g) { return f == g; }
    };
    // as the processor's manual numbers them: in pairs, the odd one the other's opposite
    const auto host = [](const Flags& f, uint32_t code) {
        const bool below = !f.c, less = f.n != f.v;
        const bool of_pair[] = {f.v, below, f.z, below || f.z, f.n, false /* parity */, less, less || f.z};
        return of_pair[code >> 1] != ((code & 1) != 0);
    };
    for (uint32_t k = 0; k < 14 * 16; k++) {
        const Flags f{(k & 1) != 0, (k & 2) != 0, (k & 4) != 0, (k & 8) != 0};
        if (semantics::condition(f, k >> 4) != host(f, uint32_t(host_cond(k >> 4)))) {
            return false;
        }
    }
    return true;
}
static_assert(conditions_agree());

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

class Translator {
   public:
    Translator(asmjit::CodeHolder& code, const Stubs& stubs, Block& block, const uint8_t* page)
        : code_(code), a_(&code), stubs_(stubs), context_(stubs.context_offset), b_(block), page_(page),
          values_(a_, context_) {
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
            values_.touched = true;  // unless shared() knows better
            b_.at.push_back(static_cast<uint32_t>(a_.offset()));
            if (native(in, &ended)) {
                b_.native++;
                if (!wrote_flags_ && values_.touched) {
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
                device_access(b_.insns[s.k], s.done);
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

    // Guest register n (not the PC) as an operand to read: its host register or its place in the CpuState.
    Operand operand(unsigned n) const {
        if (const Gp* h = host_of(n)) {
            return *h;
        }
        return reg_mem(n);
    }
    void load(const Gp& d, unsigned n) {
        a_.emit(Inst::kIdMov, d, operand(n));
    }
    // Guest register n in a host register: its own, or `tmp` loaded.
    Gp in_reg(unsigned n, const Gp& tmp) {
        if (const Gp* h = host_of(n)) {
            return *h;
        }
        load(tmp, n);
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
        slow_.push_back({a_.new_label(), done, k_, pc_, false});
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
        uint32_t pc = b_.va();
        for (const Insn& in : b_.insns) {
            pc += in.length;
        }
        for (uint32_t k = n; k-- > 0;) {
            const Insn& in = b_.insns[k];
            pc -= in.length;
            dead_flags_[k] = dead;
            dead = in.cond >= 0xE && has_shared_semantics(in) && !own(in) && work_out(in, pc) && in_registers() &&
                   !needs_flags() && (dead || (effect_.nz != Node::kNone && effect_.carry != Node::kNone &&
                                               effect_.overflow != Node::kNone));
        }
    }
    // Nothing of effect_ can fail, or go elsewhere.
    bool in_registers() const {
        return effect_.access_count == 0 && !effect_.uses_extension && effect_.exit == Effect::Exit::None;
    }
    // (That a flag stays as it was is not to need it.)
    bool needs_flags() const {
        const Effect& e = effect_;
        const auto is_old = [&](uint8_t n) {
            return n != Node::kNone && e[n].kind == Node::Kind::OldFlag && e[n].number < Node::kGe0;
        };
        return is_old(e.carry) || is_old(e.overflow) || is_old(e.saturated) ||
               std::any_of(e.nodes.begin(), e.nodes.begin() + std::ptrdiff_t(e.count),
                           [&](const Node& n) { return is_old(n.a) || is_old(n.b) || is_old(n.c); });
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
        eflags_ = Eflags::None;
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
            values_.touched = values_.touched || wrote_flags_;  // on one of the two ways here
            wrote_flags_ = false;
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

    // -------------------------------------------------------------------------------------- the instructions

    // Translates `in` natively if it has a native form. `ended`: the block's exit is written.
    bool native(const Insn& in, bool* ended) {
        const auto end = [&](bool translated) {
            *ended = translated;
            return translated;
        };
        if (has_shared_semantics(in) && !own(in)) {
            return shared(in, ended);
        }
        switch (in.op) {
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
            case Op::Mrs: return mrs(in);
            case Op::Msr: return last_ && end(msr(in));
            case Op::NeonLdStMulti: return neon_multiple(in);
            case Op::NeonThreeSame: return neon_data(in);
            // the helper's
            case Op::Undefined: case Op::It: case Op::Clrex: case Op::Cps: case Op::Srs: case Op::Rfe: case Op::Setend:
            case Op::Svc: case Op::Bkpt: case Op::Smc: case Op::Yield: case Op::Wfe: case Op::Wfi: case Op::Mcrr:
            case Op::Mrrc: case Op::NeonThreeDiff: case Op::NeonScalar: case Op::NeonShift: case Op::NeonMisc:
            case Op::NeonExt: case Op::NeonTbl: case Op::Ldm: case Op::Stm: case Op::VMrs: case Op::VMsr:
            case Op::Count_:
            // shared()'s
            case Op::And: case Op::Eor: case Op::Sub: case Op::Rsb: case Op::Add: case Op::Adc: case Op::Sbc:
            case Op::Rsc: case Op::Tst: case Op::Teq: case Op::Cmp: case Op::Cmn: case Op::Orr: case Op::Mov:
            case Op::Bic: case Op::Mvn: case Op::Orn: case Op::Movw: case Op::Movt: case Op::Mul: case Op::Mla:
            case Op::Mls: case Op::Umull: case Op::Umlal: case Op::Smull: case Op::Smlal: case Op::Umaal:
            case Op::Smulxy: case Op::Smlaxy: case Op::Smulwy: case Op::Smlawy: case Op::Smlalxy: case Op::Smuad:
            case Op::Smusd: case Op::Smlad: case Op::Smlsd: case Op::Smlald: case Op::Smlsld: case Op::Smmul:
            case Op::Smmla: case Op::Smmls: case Op::Qadd: case Op::Qsub: case Op::Qdadd: case Op::Qdsub: case Op::Ssat:
            case Op::Usat: case Op::Ssat16: case Op::Usat16: case Op::Clz: case Op::Rev: case Op::Rev16: case Op::Revsh:
            case Op::Rbit: case Op::Sel: case Op::Usad8: case Op::Usada8: case Op::Pkhbt: case Op::Pkhtb: case Op::Sxtb:
            case Op::Sxth: case Op::Sxtb16: case Op::Uxtb: case Op::Uxth: case Op::Uxtb16: case Op::Bfc: case Op::Bfi:
            case Op::Sbfx: case Op::Ubfx: case Op::B: case Op::Bl: case Op::BlxImm: case Op::Bx: case Op::BlxReg:
            case Op::Cbz: case Op::Cbnz: case Op::Tbb: case Op::Tbh: case Op::Ldr: case Op::Ldrb: case Op::Ldrh:
            case Op::Ldrsb: case Op::Ldrsh: case Op::Ldrd: case Op::Str: case Op::Strb: case Op::Strh: case Op::Strd:
            case Op::Ldrexd: case Op::Strexd: case Op::Swp: case Op::Swpb: case Op::Pld: case Op::Pli: case Op::Nop:
            case Op::Dmb: case Op::Dsb: case Op::Isb: case Op::VLdr: case Op::VStr: case Op::VLdm: case Op::VStm:
            case Op::VMovCoreS: case Op::VMovCoreD: case Op::VMovCore2S: case Op::VMovCoreScalar:
            case Op::VMovScalarCore: case Op::VMla: case Op::VMls: case Op::VNmla: case Op::VNmls: case Op::VNmul:
            case Op::VMul: case Op::VAdd: case Op::VSub: case Op::VDiv: case Op::VMovImm: case Op::VMovReg:
            case Op::VAbs: case Op::VNeg: case Op::VSqrt: case Op::VCmp: case Op::VCmpe: case Op::VCvtFF:
            case Op::VCvtToFloat: case Op::VCvtToInt: case Op::VCvtFixed: case Op::VCvtHalf: case Op::NeonImm:
            case Op::NeonDup: case Op::NeonLdStLane: case Op::NeonLdStAll:
                break;
        }
        return false;
    }
    // Described in semantics.h, and yet done here in a way of its own: the exclusives, whose helper does all of them,
    // and UADD8 and USUB8, which have an instruction of the host's for their four lanes. Isb leaves the block.
    static bool own(const Insn& in) {
        const bool exclusive = in.op == Op::Ldrex || in.op == Op::Ldrexb || in.op == Op::Ldrexh || in.op == Op::Strex ||
                               in.op == Op::Strexb || in.op == Op::Strexh;
        return exclusive || in.op == Op::Isb || (in.op == Op::Parallel && (in.sub == kUadd8 || in.sub == kUsub8));
    }
    static constexpr uint32_t kUadd8 = 3 * 6 + 4;
    static constexpr uint32_t kUsub8 = 3 * 6 + 5;

    // ---------------------------------------------------------------- what semantics.h describes (expressions.h)

    // effect_ of `in`; false if it is not one to be done here.
    [[gnu::noinline]] bool work_out(const Insn& in, uint32_t pc) {
        Expressions x(effect_, pc, page_);
        return perform(x, in) && effect_.supported && is_one_access() && (!effect_.sets_flags() || can_set_flags());
    }
    // All of the memory in one piece, in order
    bool is_one_access() {
        const auto root = [&](uint8_t at) {
            const Node& n = effect_[at];
            const bool is_sum = n.kind == Node::Kind::Add && effect_.is_constant(n.b);
            return n.kind == Node::Kind::Constant ? Node::kNone : is_sum ? n.a : at;
        };
        values_.begin(effect_);
        uint32_t next = 0;
        for (size_t k = 0; k < effect_.access_count; k++) {
            const Effect::Access& a = effect_.accesses[k];
            const uint32_t at = values_.offset(a.at);
            if (k != 0 && (at != next || root(a.at) != root(effect_.accesses[0].at))) {
                return false;
            }
            next = at + a.bytes;
        }
        return true;
    }
    // Whether N Z C V are those that the host's own ADD, SUB, ADC or SBB leaves (C inverted by the last two)
    bool is_arithmetic() const {
        const Effect& e = effect_;
        if (e.nz == Node::kNone || e.carry == Node::kNone || e.overflow == Node::kNone) {
            return false;
        }
        using Kind = Node::Kind;
        const Node& r = e[e.nz];
        const bool adds = r.kind == Kind::Add || r.kind == Kind::AddWithCarry;
        const bool carries = r.kind == Kind::AddWithCarry || r.kind == Kind::SubtractWithCarry;
        if (!adds && !carries && r.kind != Kind::Subtract) {
            return false;
        }
        const Node carry = carries ? Node{Kind::CarryOf, 4, e.nz}
                                   : Node{adds ? Kind::Carried : Kind::NoBorrow, 4, r.a, r.b};
        const Node overflow{adds ? Kind::SumOverflows : Kind::DifferenceOverflows, 4, r.a, r.b,
                            carries ? e.nz : Node::kNone};
        return e[e.carry] == carry && e[e.overflow] == overflow;
    }
    bool can_set_flags() const {
        const Effect& e = effect_;
        if (is_arithmetic()) {
            return std::ranges::all_of(e.registers, [&](uint8_t n) { return n == Node::kNone || n == e.nz; });
        }
        const auto on_its_own = [&](uint8_t n) {
            return n == Node::kNone || (e[n].kind != Node::Kind::CarryOf && e[n].c == Node::kNone) ||
                   e[n].kind == Node::Kind::Select;
        };
        return (e.nz != Node::kNone || e.takes_comparison) && on_its_own(e.carry) && on_its_own(e.overflow);
    }

    bool shared(const Insn& in, bool* ended) {
        const Effect& e = effect_;
        if (!work_out(in, pc_) || (e.exit != Effect::Exit::None && !last_)) {
            return false;
        }
        values_.touched = false;
        const bool changes_registers =
            std::ranges::any_of(e.registers, [](uint8_t n) { return n != Node::kNone; });
        if (e.exit == Effect::Exit::Jump && e.is_constant(e.to) && in.cond < 0xE && !changes_registers) {
            jump_if(in.cond, new_link(uint32_t(e[e.to].number), b_.thumb()), true);
            note_jump();
            exit_to(next_, b_.thumb());
            *ended = true;
            return true;
        }
        Label skip;
        const bool conditional = condition(in, &skip);
        Label done;
        const bool can_fail = e.access_count != 0 || e.uses_extension;
        if (can_fail) {
            done = a_.new_label();
            values_.slow = slow_path(done);
            values_.touched = true;
        }
        if (e.uses_extension) {
            a_.test(byte_ptr(kState, context_ + kCtxVfp), imm(1u << (computes() ? kVfpNativeBit : kVfpEnabledBit)));
            a_.jz(values_.slow);
        }
        if (e.access_count != 0) {
            const Effect::Access& first = e.accesses[0];
            const Effect::Access& last = e.accesses[e.access_count - 1];
            slow_.back().device = e.access_count == 1 && first.bytes <= 4 && !e.uses_extension &&
                                  e.exit == Effect::Exit::None;
            values_.begin(e);
            values_.want(first.at);
            values_.count();
            const Gp at = values_.value(first.at);
            move(eax, at);
            const uint32_t bytes = values_.offset(last.at) + last.bytes - values_.offset(first.at);
            host_address(!e.stores, bytes, first.aligned, values_.slow);
        }
        carry_out(false);
        if (e.exit != Effect::Exit::None) {
            leave_block();
            if (can_fail) {
                a_.bind(done);  // (what the helper loaded was the next instruction's own address)
                leave_at(next_);
            }
            if (conditional) {
                a_.bind(skip);
                exit_to(next_, b_.thumb());
            }
            *ended = true;
            return true;
        }
        if (can_fail) {
            a_.bind(done);
            values_.touched = true;
        }
        end_condition(conditional, skip);
        return true;
    }
    // It needs the host's floating point to be in the FPSCR's mode.
    bool computes() const {
        for (size_t k = 0; k < effect_.count; k++) {
            const Node::Kind kind = effect_.nodes[k].kind;
            if (values_.is_float(uint8_t(k)) || kind == Node::Kind::ToInteger || kind == Node::Kind::ToUnsigned) {
                return true;
            }
        }
        return effect_.compares;
    }

    // Out of line: the transfer `in`, whose address is in eax, to `done` if it was a device's register.
    void device_access(const Insn& in, const Label& done) {
        if (!work_out(in, pc_)) {
            return;
        }
        const Effect::Access& access = effect_.accesses[0];
        if (effect_.stores) {
            const Node& v = effect_[access.value];
            if (v.kind == Node::Kind::Register) {
                load(esi, unsigned(v.number));
            } else {
                a_.mov(esi, imm(uint32_t(v.number)));  // the PC
            }
        }
        const Label not_device = a_.new_label();
        call_quick(effect_.stores ? Quick::Store : Quick::Load, access.bytes, not_device);
        carry_out(true);
        a_.cmp(ctx32(kCtxLeave), imm(0));
        a_.je(done);
        leave_at(next_);
        a_.bind(not_device);
    }

    // What effect_ says, now that nothing can stop it but its own floats: the address is where host_address() leaves
    // it, or (`quick`) the quick helper has made the access and what it loaded is in eax. All but the exit.
    void carry_out(bool quick) {
        const Effect& e = effect_;
        const bool sets = (e.nz != Node::kNone || e.takes_comparison) && !dead_flags_[k_];
        const bool arithmetic = sets && is_arithmetic();
        const bool others = sets && !arithmetic && !e.takes_comparison;
        const bool is_kept = std::ranges::find(e.registers, e.nz) != e.registers.end();
        values_.begin(e);
        if (!quick && e.stores) {
            for (size_t k = 0; k < e.access_count; k++) {
                values_.want(e.accesses[k].value);
            }
        }
        for (const uint8_t n : e.registers) {
            values_.want(n);
        }
        for (size_t k = 0; k < e.extension_count; k++) {
            values_.want(e.extension[k].value);
        }
        values_.want(e.saturated);
        if (e.compares) {
            values_.want(e.compared_a);
            values_.want(e.compared_b);
        }
        if (arithmetic && !is_kept) {
            values_.want(e.nz);
        }
        if (others) {
            values_.want(e.nz);
            values_.want(e.carry);
            values_.want(e.overflow);
        }
        values_.want(e.to);
        values_.count();
        if (e.access_count != 0 && !quick) {
            values_.memory_is_there();
        } else if (quick && !e.stores) {
            for (size_t k = 0; k < e.count; k++) {
                if (e.nodes[k].kind == Node::Kind::Loaded) {
                    values_.loaded_is_there(uint8_t(k));
                }
            }
        }
        if (e.stores && !quick) {
            store_all();
        }
        if (e.compares) {
            compare();
        }
        if (e.takes_comparison && !dead_flags_[k_]) {
            take_comparison();
        }
        if (e.saturated != Node::kNone) {
            const Gp q = flag_in_register(e.saturated, true);
            a_.shl(q, imm(std::countr_zero(kCpsrQ)));
            a_.or_(dword_ptr(kState, kStateCpsr), q);
            values_.give_back(q);
        }
        if (arithmetic) {
            arithmetic_with_flags();
        } else {
            NewCarry carry;
            if (others) {
                carry = prepare_carry();
            }
            hold_target();
            write_registers();
            write_extension();
            if (others) {
                write_flags(carry);
            }
        }
    }

    // The flag as 0 or 1 (or the other way around), in a temporary to give back
    Gp flag_in_register(uint8_t n, bool set) {
        const CondCode c = values_.test(n);
        values_.done(n);
        const Gp r = values_.temporary();
        a_.set(set ? c : negate_cond(c), r.r8());
        a_.movzx(r, r.r8());
        return r;
    }

    void arithmetic_with_flags() {
        const Effect& e = effect_;
        const Node& r = e[e.nz];
        const bool adds = r.kind == Node::Kind::Add || r.kind == Node::Kind::AddWithCarry;
        const auto rd = std::ranges::find(e.registers, e.nz);
        if (rd == e.registers.end() && r.kind == Node::Kind::Subtract) {
            Operand x = values_.source(r.a);
            const Operand y = values_.source(r.b);
            if (x.is_imm() || (x.is_mem() && y.is_mem())) {
                x = values_.value(r.a);
            }
            a_.emit(Inst::kIdCmp, x, y);
        } else {
            const auto n = unsigned(rd - e.registers.begin());
            const Gp v = values_.with_flags(e.nz, rd == e.registers.end() ? nullptr : host_of(n));
            if (rd != e.registers.end()) {
                commit(n, v);  // (leaves the host's flags)
            }
        }
        if (adds) {
            a_.cmc();
        }
        arith_flags();
    }

    // C and V that are not the host's own for the result
    struct NewCarry {
        std::optional<bool> known;     // C
        Gp inverted;                   // if it is not
        bool changes_overflow = false;
        std::optional<bool> overflow;  // V
        Gp overflow_in;
    };
    NewCarry prepare_carry() {
        const Effect& e = effect_;
        NewCarry out;
        const auto known = [&](uint8_t n) {
            values_.done(n);
            return e[n].number != 0;
        };
        if (e.carry == Node::kNone) {
            out.inverted = values_.temporary();
            a_.movzx(out.inverted, flags_ah());
            a_.and_(out.inverted, imm(1));
            values_.touched = true;
        } else if (e.is_constant(e.carry)) {
            out.known = known(e.carry);
        } else {
            out.inverted = flag_in_register(e.carry, false);
        }
        out.changes_overflow = e.overflow != Node::kNone;
        if (out.changes_overflow && e.is_constant(e.overflow)) {
            out.overflow = known(e.overflow);
        } else if (out.changes_overflow) {
            out.overflow_in = flag_in_register(e.overflow, true);
        }
        return out;
    }
    void out_of_eax(Gp& r) {  // (the host's flags stay)
        if (r.is_valid() && r.id() == eax.id()) {
            const Gp t = values_.temporary();
            a_.mov(t, eax);
            values_.give_back(eax);
            r = t;
        }
    }
    void write_flags(NewCarry carry) {
        values_.test_sign(effect_.nz);
        if (carry.known && carry.overflow && !*carry.overflow) {  // what a test leaves, but for C
            if (!*carry.known) {
                a_.stc();
            }
            arith_flags();
            return;
        }
        out_of_eax(carry.inverted);
        out_of_eax(carry.overflow_in);
        a_.lahf();  // (by now eax is free)
        a_.movzx(eax, ah);
        if (!carry.known) {
            a_.lea(eax, ptr(rax, carry.inverted.r64()));
            values_.give_back(carry.inverted);
        } else if (!*carry.known) {
            a_.lea(eax, ptr(rax, 1));
        }
        a_.mov(flags_ah(), al);
        if (carry.overflow) {
            a_.mov(byte_ptr(kState, context_ + kCtxFlags), imm(*carry.overflow ? 1 : 0));
        } else if (carry.changes_overflow) {
            a_.mov(byte_ptr(kState, context_ + kCtxFlags), carry.overflow_in.r8());
            values_.give_back(carry.overflow_in);
        }
        eflags_ = Eflags::NZ;
        wrote_flags_ = true;
    }

    // ---- memory

    // `bytes` (a multiple of 4) between the accesses' memory from `at` and the CpuState at `offset`
    void copy(bool to_state, int32_t offset, const Mem& at, uint32_t bytes) {
        uint32_t k = 0;
        const auto piece = [&](uint32_t size, const auto& emit) {
            for (; k + size <= bytes; k += size) {
                Mem memory = at.clone_adjusted(k);
                Mem state = ptr(kState, offset + int32_t(k));
                memory.set_size(size);
                state.set_size(size);
                emit(memory, state);
            }
        };
        piece(16, [&](const Mem& memory, const Mem& state) {
            a_.movups(xmm0, to_state ? memory : state);
            a_.movups(to_state ? state : memory, xmm0);
        });
        if (k == bytes) {
            return;
        }
        const Gp t = values_.temporary();
        for (const Gp& v : {t.r64(), t}) {
            piece(v.size(), [&](const Mem& memory, const Mem& state) {
                a_.mov(v, to_state ? memory : state);
                a_.mov(to_state ? state : memory, v);
            });
        }
        values_.give_back(t);
    }
    // Where the CpuState has a register whose home that is, or an extension register
    std::optional<int32_t> home(uint8_t n) const {
        const Node& node = effect_[n];
        if (values_.is_worked_out(n) || node.bytes < 4) {
            return std::nullopt;
        }
        if (node.kind == Node::Kind::Element) {
            return kStateD + int32_t(node.number);
        }
        if (node.kind == Node::Kind::Register && host_of(unsigned(node.number)) == nullptr) {
            return kStateR + int32_t(4 * node.number);
        }
        return std::nullopt;
    }
    void store_all() {
        const Effect& e = effect_;
        for (size_t k = 0; k < e.access_count;) {
            const Effect::Access& access = e.accesses[k];
            const Mem at = values_.memory(k, access.bytes);
            const auto from = home(access.value);
            if (from && effect_[access.value].bytes == access.bytes) {  // (neighbours there too, at once)
                uint32_t bytes = 0;
                do {
                    bytes += e.accesses[k].bytes;
                    values_.drop(e.accesses[k].value);
                    k++;
                } while (k < e.access_count && home(e.accesses[k].value) == *from + int32_t(bytes) &&
                         effect_[e.accesses[k].value].bytes == e.accesses[k].bytes);
                copy(false, *from, at, bytes);
                continue;
            }
            if (e.is_constant(access.value) && access.bytes <= 4) {
                a_.mov(at, imm(int32_t(uint32_t(e[access.value].number))));
            } else {
                const Gp v = values_.value(access.value);
                switch (access.bytes) {
                    case 1: a_.mov(at, v.r8()); break;
                    case 2: a_.mov(at, v.r16()); break;
                    case 4: a_.mov(at, v); break;
                    default: a_.mov(at, v.r64()); break;
                }
            }
            values_.done(access.value);
            k++;
        }
        values_.free_memory();
    }

    // ---- registers

    static Node old_register(unsigned n) { return {.kind = Node::Kind::Register, .number = n}; }

    // What was loaded for the registers whose home is the CpuState, neighbours at once
    void copy_loaded(std::array<uint8_t, 15>& registers) {
        const Effect& e = effect_;
        const auto is_copy = [&](unsigned n) {
            const uint8_t node = n < 15 ? registers[n] : Node::kNone;
            return node != Node::kNone && host_of(n) == nullptr && e[node].kind == Node::Kind::Loaded &&
                   e.accesses[e[node].number].bytes == 4 && values_.uses(node) == 1 && !values_.is_worked_out(node) &&
                   !values_.needs(old_register(n));
        };
        for (unsigned n = 0; n < 15; n++) {
            if (!is_copy(n) || !is_copy(n + 1)) {
                continue;
            }
            const size_t first = e[registers[n]].number;
            const unsigned from = n;
            for (; is_copy(n) && e[registers[n]].number == first + (n - from); n++) {
            }
            copy(true, kStateR + int32_t(4 * from), values_.memory(first, 4), 4 * (n - from));
            for (unsigned k = from; k < n; k++) {
                values_.drop_loaded(registers[k]);
                registers[k] = Node::kNone;
            }
            n--;
        }
    }
    void write_registers() {
        std::array<uint8_t, 15> registers = effect_.registers;
        copy_loaded(registers);
        std::array<uint8_t, 15> later;
        later.fill(Node::kNone);
        while (true) {
            unsigned some = 15;
            unsigned next = 15;
            for (unsigned n = 0; n < 15 && next == 15; n++) {
                if (registers[n] != Node::kNone) {
                    some = n;
                    next = values_.needs(old_register(n), registers[n]) ? 15 : n;
                }
            }
            if (some == 15) {
                break;
            }
            if (next == 15) {  // each is needed for another yet
                values_.prepare_copy(registers[some]);
                later[some] = std::exchange(registers[some], Node::kNone);
                continue;
            }
            write_register(next, std::exchange(registers[next], Node::kNone));
        }
        for (unsigned n = 0; n < 15; n++) {
            if (later[n] != Node::kNone) {
                write_register(n, later[n]);
            }
        }
    }
    void write_register(unsigned n, uint8_t node) {
        const Effect& e = effect_;
        if (const Gp* h = host_of(n)) {
            move(*h, values_.value(node, h));
            values_.is_in_guest(node, n);
            values_.done(node);
            return;
        }
        if (e.is_constant(node)) {
            a_.mov(reg_mem(n), imm(int32_t(uint32_t(e[node].number))));
        } else if (e[node].kind == Node::Kind::Add && e.is_constant(e[node].b) && e[e[node].a] == old_register(n) &&
                   values_.uses(node) == 1 && !values_.is_worked_out(node) && !values_.is_worked_out(e[node].a)) {
            a_.add(reg_mem(n), imm(int32_t(uint32_t(e[e[node].b].number))));
            values_.touched = true;
            values_.drop(node);
            return;
        } else {
            a_.mov(reg_mem(n), values_.value(node));
        }
        values_.done(node);
    }

    void write_extension() {
        const Effect& e = effect_;
        std::array<bool, Effect::kAccesses> later{};
        for (size_t k = 0; k < e.extension_count;) {
            const Effect::ExtensionWrite& w = e.extension[k];
            const auto is_copy = [&](size_t j) {
                const uint8_t n = e.extension[j].value;
                return e[n].kind == Node::Kind::Loaded && e.accesses[e[n].number].bytes >= 4 && values_.uses(n) == 1 &&
                       e[n].bytes == e.extension[j].bytes;
            };
            if (is_copy(k)) {  // (nothing that loads reads one)
                const size_t first = e[w.value].number;
                uint32_t bytes = 0;
                size_t j = k;
                for (; j < e.extension_count && is_copy(j) && e[e.extension[j].value].number == first + (j - k) &&
                       e.extension[j].from == w.from + bytes;
                     j++) {
                    bytes += e.extension[j].bytes;
                }
                copy(true, kStateD + int32_t(w.from), values_.memory(first, 4), bytes);
                for (; k < j; k++) {
                    values_.drop_loaded(e.extension[k].value);
                }
                continue;
            }
            if (values_.needs_bytes(w.from, w.bytes, w.value)) {
                values_.prepare(w.value);
                later[k] = true;
            } else {
                write_extension(w);
            }
            k++;
        }
        for (size_t k = 0; k < e.extension_count; k++) {
            if (later[k]) {
                write_extension(e.extension[k]);
            }
        }
    }
    void write_extension(const Effect::ExtensionWrite& w) {
        const Mem to(kState, kStateD + int32_t(w.from), w.bytes);
        if (values_.is_float(w.value)) {
            const Vec v = values_.vector(w.value);
            if (w.bytes == 8) a_.movsd(to, v); else a_.movss(to, v);
            return;
        }
        if (effect_.is_constant(w.value) && w.bytes <= 4) {
            a_.mov(to, imm(int32_t(uint32_t(effect_[w.value].number))));
        } else {
            const Gp v = values_.value(w.value);
            switch (w.bytes) {
                case 1: a_.mov(to, v.r8()); break;
                case 2: a_.mov(to, v.r16()); break;
                case 4: a_.mov(to, v); break;
                default: a_.mov(to, v.r64()); break;
            }
        }
        values_.done(w.value);
    }

    // VCMP, VCMPE: to the FPSCR. (Nothing else is going on: eax and ecx are free.)
    void compare() {
        const Effect& e = effect_;
        const bool dbl = e[e.compared_a].bytes == 8;
        const Vec x = values_.vector(e.compared_a);
        const Operand y = values_.float_source(e.compared_b);
        const auto id = e.compares_any ? (dbl ? Inst::kIdComisd : Inst::kIdComiss)
                                       : (dbl ? Inst::kIdUcomisd : Inst::kIdUcomiss);
        a_.emit(id, x, y);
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
    }
    void take_comparison() {
        a_.mov(eax, dword_ptr(kState, kStateFpscr));
        a_.shr(eax, imm(28));
        a_.mov(ecx, imm(kFlagMask));
        a_.pdep(eax, eax, ecx);
        a_.xor_(eax, imm(kFlagNotC));
        a_.mov(flags_mem(), eax);
    }

    // ---- where it goes

    // A target in a register that is about to be written goes to a temporary first. (BLX LR)
    void hold_target() {
        const Effect& e = effect_;
        if (e.to != Node::kNone && e[e.to].kind == Node::Kind::Register && e.registers[e[e.to].number] != Node::kNone) {
            values_.prepare_copy(e.to);
        }
    }
    void leave_block() {
        const Effect& e = effect_;
        if (e.exit == Effect::Exit::JumpIf) {
            const CondCode c = values_.test(e.to);
            a_.long_().j(c, new_link(e.target, b_.thumb()));
            note_jump();
            exit_to(next_, b_.thumb());
            return;
        }
        const bool exchanges = e.exit == Effect::Exit::Exchange;
        if (e.is_constant(e.to)) {
            const auto to = uint32_t(e[e.to].number);
            const bool thumb = exchanges ? (to & 1) != 0 : b_.thumb();
            if (thumb != b_.thumb()) {
                if (thumb) {
                    a_.or_(dword_ptr(kState, kStateCpsr), imm(int32_t(kCpsrT)));
                } else {
                    a_.and_(dword_ptr(kState, kStateCpsr), imm(int32_t(~kCpsrT)));
                }
            }
            exit_to(to, thumb);
            return;
        }
        move(eax, values_.value(e.to));
        if (exchanges) {
            exit_bx();
        } else {
            a_.and_(eax, imm(b_.thumb() ? ~1 : ~3));
            if (b_.thumb()) {
                a_.or_(eax, imm(1));
            }
            exit_key();
        }
    }

    // -------------------------------------------------------------------------------------- loads and stores

    // The host address of `bytes` at the guest address in eax -- `aligned` (a power of two) and all on one page the
    // software TLB holds for this access -- as rcx + rax; else to `slow`, nothing done. Leaves eax the address's
    // offset in its page.
    void host_address(bool load_access, uint32_t bytes, uint32_t aligned, const Label& slow) {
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
        a_.and_(eax, imm(0xFFF));
    }
    static_assert(sizeof(SoftTlbEntry) == 16);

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

    // ------------------------------------------------------------------------------------------- Advanced SIMD

    // VLDn/VSTn of multiple structures (n = 1 is shared()'s): each element moved where the interpreter moves it, in
    // its order, when the whole transfer is on one page the software TLB holds; else the helper (alignment faults
    // included).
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
            host_address(is_load, bytes, 4, slow);  // word aligned, so every element is
            a_.add(rcx, rax);
            interleave(in, is_load, n, regs, inc, esize);
            if (in.rm == 13) {
                a_.add(esi, imm(bytes));
                commit(in.rn, esi);
            } else if (in.rm != 15) {
                a_.emit(Inst::kIdAdd, esi, operand(in.rm));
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
    // (Those that take no notice of the elements are shared().)
    bool neon_data(const Insn& in) {
        const auto op = static_cast<NeonOp>(in.sub);
        if (op == NeonOp::VaddF || op == NeonOp::VsubF || op == NeonOp::VmulF) {
            return neon_float(in, op);
        }
        const bool add = op == NeonOp::Vadd;
        if ((!add && op != NeonOp::Vsub) || in.size > 4) {
            return false;
        }
        const bool quad = in.has(flag::kQuad);
        return vfp_guarded(in, kVfpEnabledBit, [&](const Label&) {
            load_vector(xmm0, in.rn, quad);
            load_vector(xmm1, in.rm, quad);
            switch (in.size) {
                case 1: a_.emit(add ? Inst::kIdPaddb : Inst::kIdPsubb, xmm0, xmm1); break;
                case 2: a_.emit(add ? Inst::kIdPaddw : Inst::kIdPsubw, xmm0, xmm1); break;
                default: a_.emit(add ? Inst::kIdPaddd : Inst::kIdPsubd, xmm0, xmm1); break;
            }
            store_vector(in.rd, xmm0, quad);
        });
    }

    // VADD, VSUB, VMUL.F32 by the standard FPSCR value: denormals are zero, a NaN is the default
    // one. In lanes that are zero or well inside the normal range, before and after, x86 does the same and can raise
    // no flag but Inexact; anything else goes to the helper, with the flags the host raised on the way taken back.
    bool neon_float(const Insn& in, NeonOp op) {
        const bool quad = in.has(flag::kQuad);
        return vfp_guarded(in, kVfpEnabledBit, [&](const Label& slow) {
            const Label good = a_.new_label();
            a_.stmxcsr(ctx32(kCtxMxcsr));
            load_vector(xmm0, in.rn, quad);
            load_vector(xmm1, in.rm, quad);
            a_.movaps(xmm2, xmm0);
            if (op == NeonOp::VaddF) a_.addps(xmm2, xmm1);
            else if (op == NeonOp::VsubF) a_.subps(xmm2, xmm1);
            else a_.mulps(xmm2, xmm1);
            a_.pcmpeqd(xmm5, xmm5);  // all ones: minus one
            a_.movdqa(xmm4, xmm5);
            a_.psrld(xmm4, imm(1));
            a_.pand(xmm0, xmm4);
            a_.pand(xmm1, xmm4);
            a_.pand(xmm4, xmm2);  // the three magnitudes
            if (op == NeonOp::VmulF) {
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
        bool device;  // a transfer to try as a device's register first
    };

    Thrower thrower_;
    asmjit::CodeHolder& code_;
    Assembler a_;
    const Stubs& stubs_;
    int32_t context_;
    Block& b_;
    const uint8_t* page_;
    Values values_;
    Effect effect_;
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
