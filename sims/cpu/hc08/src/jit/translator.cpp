#include "hc08/jit/translator.h"

#include <asmjit/core.h>

#include <cstring>
#include <utility>

#include "common/jit/jit_error.h"
#include "expressions.h"
#include "hc08/jit/block_assembler.h"
#include "hc08/semantics.h"

namespace sim::hc08::jit {

namespace {

// What the JIT leaves to the interpreter.
constexpr bool is_helper(Op op) {
    switch (op) {
        case Op::Div:
        case Op::Rti:
        case Op::Swi:
        case Op::Tap:
        case Op::Stop:
        case Op::Wait:
        case Op::Illegal:
            return true;
        case Op::Brset:
        case Op::Brclr:
        case Op::Bset:
        case Op::Bclr:
        case Op::Bra:
        case Op::Brn:
        case Op::Bhi:
        case Op::Bls:
        case Op::Bcc:
        case Op::Bcs:
        case Op::Bne:
        case Op::Beq:
        case Op::Bhcc:
        case Op::Bhcs:
        case Op::Bpl:
        case Op::Bmi:
        case Op::Bmc:
        case Op::Bms:
        case Op::Bil:
        case Op::Bih:
        case Op::Bge:
        case Op::Blt:
        case Op::Bgt:
        case Op::Ble:
        case Op::Bsr:
        case Op::Neg:
        case Op::Com:
        case Op::Lsr:
        case Op::Ror:
        case Op::Asr:
        case Op::Lsl:
        case Op::Rol:
        case Op::Dec:
        case Op::Inc:
        case Op::Tst:
        case Op::Clr:
        case Op::Cbeq:
        case Op::Dbnz:
        case Op::Mov:
        case Op::Ldhx:
        case Op::Sthx:
        case Op::Cphx:
        case Op::Aix:
        case Op::Ais:
        case Op::Sub:
        case Op::Cmp:
        case Op::Sbc:
        case Op::Cpx:
        case Op::And:
        case Op::Bit:
        case Op::Lda:
        case Op::Sta:
        case Op::Eor:
        case Op::Adc:
        case Op::Ora:
        case Op::Add:
        case Op::Jmp:
        case Op::Jsr:
        case Op::Ldx:
        case Op::Stx:
        case Op::Mul:
        case Op::Rts:
        case Op::Pula:
        case Op::Psha:
        case Op::Pulx:
        case Op::Pshx:
        case Op::Pulh:
        case Op::Pshh:
        case Op::Clrh:
        case Op::Txs:
        case Op::Tsx:
        case Op::Tax:
        case Op::Txa:
        case Op::Clc:
        case Op::Sec:
        case Op::Cli:
        case Op::Sei:
        case Op::Nop:
        case Op::Nsa:
        case Op::Daa:
        case Op::Tpa:
        case Op::Rsp:
            break;
    }
    return false;
}

// Whether the registers suffice for every instruction. (With operands that do not fold: what folds needs fewer.)
consteval bool all_fit() {
    for (const auto* const page : {&kOpcodes, &kOpcodes9E}) {
        for (const OpInfo& info : *page) {
            if (is_helper(info.op)) {
                continue;
            }
            const Insn in{.op = info.op, .mode = info.mode, .length = info.length, .cycles = 1, .bit = 3, .b = {0x92, 0x35, 0x57}};
            Expressions e(0x1234);
            if (!perform(e, in) || !e.finish()) {
                return false;
            }
        }
    }
    return true;
}
static_assert(all_fit());

class Translator {
   public:
    Translator(BlockAssembler& a, uint16_t pc) : a_(a), pc_(pc) {
    }

    // one instruction at pc_; `remaining` = the cycles of the instructions after it; returns false when it ended the
    // block (the code has left)
    bool instruction(const Insn& in, uint32_t remaining, bool last);

   private:
    // leave for the engine loop at once (a helper access changed what it must check)
    void exit_now() {
        a_.store_state_imm(kStatePc, pc_, 2);
        a_.leave();
    }
    void helper(const Insn& in, uint32_t remaining);

    BlockAssembler& a_;
    uint16_t pc_;
    // the previous instruction was a native CLI: after this one, leave if an interrupt can now be taken
    bool check_irq_after_ = false;
};

void Translator::helper(const Insn& in, uint32_t remaining) {
    // execute_insn needs the instruction's own pc in the state
    a_.store_state_imm(kStatePc, pc_, 2);
    a_.call_step(0, &in, remaining);
    const size_t go_on = a_.new_label();
    a_.branch_if(JCond::Ne, 0, 0, go_on);
    a_.leave();
    a_.bind(go_on);
}

bool Translator::instruction(const Insn& in, uint32_t remaining, bool last) {
    const bool check_irq = std::exchange(check_irq_after_, false);

    // CLI last in its block: the helper sets the interrupt delay in the state for the engine loop
    if (is_helper(in.op) || (in.op == Op::Cli && last)) {
        // execute_insn leaves the state's pc right whatever happens
        helper(in, remaining);
        pc_ = uint16_t(pc_ + in.length);
        if (ends_block(in) || last) {
            a_.leave();
            return false;
        }
        return true;
    }

    a_.add_cycles(in.cycles);
    pc_ = uint16_t(pc_ + in.length);
    Expressions e(pc_);
    if (!perform(e, in) || !e.finish()) {
        throw sim::jit::JitError(std::string("translator: no form for ") + mnemonic(in.op));
    }
    e.emit(a_);
    // (not last in the block: the next instruction runs here undisturbed, CLI's delay)
    check_irq_after_ = e.unmasked;
    if (e.leaves()) {
        return false;
    }

    // after CLI and one more instruction: an interrupt the engine loop would take now ends the block
    if (check_irq) {
        const size_t no_irq = a_.new_label();
        a_.load_irq_lines(0);
        a_.branch_if(JCond::Eq, 0, 0, no_irq);
        a_.load_state(1, kStateCcr, 1);
        a_.op_imm(JOp::And, 1, 1, ccr::kI);
        a_.branch_if(JCond::Ne, 1, 0, no_irq);
        exit_now();
        a_.bind(no_irq);
    }

    // a helper access (a device, a flash write, code in RAM) made the engine's view change: leave after this
    // instruction so the interrupt and limit checks run where the interpreter runs them
    const size_t go_on = a_.new_label();
    a_.load_exit(0);
    a_.branch_if(JCond::Eq, 0, 0, go_on);
    exit_now();
    a_.bind(go_on);

    if (last) {
        a_.dispatch_imm(pc_);
        return false;
    }
    return true;
}

}  // namespace

bool ends_block(const Insn& in) {
    switch (in.op) {
        case Op::Brset:
        case Op::Brclr:
        case Op::Bsr:
        case Op::Bra:
        case Op::Brn:
        case Op::Bhi:
        case Op::Bls:
        case Op::Bcc:
        case Op::Bcs:
        case Op::Bne:
        case Op::Beq:
        case Op::Bhcc:
        case Op::Bhcs:
        case Op::Bpl:
        case Op::Bmi:
        case Op::Bmc:
        case Op::Bms:
        case Op::Bil:
        case Op::Bih:
        case Op::Bge:
        case Op::Blt:
        case Op::Bgt:
        case Op::Ble:
        case Op::Jmp:
        case Op::Jsr:
        case Op::Rts:
        case Op::Rti:
        case Op::Swi:
        case Op::Stop:
        case Op::Wait:
        case Op::Illegal:
        case Op::Cbeq:
        case Op::Dbnz:
        // TAP may clear I with the interrupt delay: the engine decides what comes next (CLI and SEI are native)
        case Op::Tap:
            return true;
        case Op::Bset:
        case Op::Bclr:
        case Op::Neg:
        case Op::Com:
        case Op::Lsr:
        case Op::Ror:
        case Op::Asr:
        case Op::Lsl:
        case Op::Rol:
        case Op::Dec:
        case Op::Inc:
        case Op::Tst:
        case Op::Clr:
        case Op::Mov:
        case Op::Ldhx:
        case Op::Sthx:
        case Op::Cphx:
        case Op::Aix:
        case Op::Ais:
        case Op::Sub:
        case Op::Cmp:
        case Op::Sbc:
        case Op::Cpx:
        case Op::And:
        case Op::Bit:
        case Op::Lda:
        case Op::Sta:
        case Op::Eor:
        case Op::Adc:
        case Op::Ora:
        case Op::Add:
        case Op::Ldx:
        case Op::Stx:
        case Op::Mul:
        case Op::Div:
        case Op::Nsa:
        case Op::Daa:
        case Op::Tpa:
        case Op::Pula:
        case Op::Psha:
        case Op::Pulx:
        case Op::Pshx:
        case Op::Pulh:
        case Op::Pshh:
        case Op::Clrh:
        case Op::Txs:
        case Op::Tsx:
        case Op::Tax:
        case Op::Txa:
        case Op::Clc:
        case Op::Sec:
        case Op::Cli:
        case Op::Sei:
        case Op::Rsp:
        case Op::Nop:
            break;
    }
    return false;
}

bool host_supported() {
#if defined(__aarch64__) || defined(__x86_64__)
    return true;
#else
    return false;
#endif
}

std::unique_ptr<TranslatedBlock> translate(sim::jit::CodeMemory& memory, uint16_t pc, std::vector<Insn> insns) {
    auto block = std::make_unique<TranslatedBlock>();
    block->pc = pc;
    block->insns = std::move(insns);
    for (const Insn& in : block->insns) {
        block->cycles += in.cycles;
        if (is_helper(in.op)) {
            block->helpers++;
        } else {
            block->native++;
        }
    }

    asmjit::CodeHolder code;
    code.init(asmjit::Environment::host());
    std::unique_ptr<BlockAssembler> a = make_host_assembler(&code);
    if (!a) {
        throw sim::jit::JitError("no JIT assembler for this host");
    }

    a->prologue();
    Translator t(*a, pc);
    uint32_t remaining = block->cycles;
    for (size_t k = 0; k < block->insns.size(); k++) {
        const Insn& in = block->insns[k];
        remaining -= in.cycles;
        if (!t.instruction(in, remaining, k + 1 == block->insns.size())) {
            break;
        }
    }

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
        code.copy_flattened_data(span->data(), span->size()) != asmjit::Error::kOk) {
        throw sim::jit::JitError("asmjit relocate/copy failed");
    }
    std::memcpy(&block->entry, &runs_at, sizeof(runs_at));
    block->chain.body = runs_at + a->body_offset();
    block->chain.cycles = block->cycles;
    return block;
}

}  // namespace sim::hc08::jit
