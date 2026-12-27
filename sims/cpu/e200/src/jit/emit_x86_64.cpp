// x86-64, System V ABI. Registers while native code runs:
//
//   rbx             the CpuState (and what else native code uses of the Machine, at fixed distances)
//   ebp             the budget: cycles left before the limit, less what the running trace is charged for already
//   eax, ecx, edx   temporaries; xmm0 and xmm1 too
//   the ten others  values of the trace (kPool)
//   xmm2..xmm15     copies of the values SPE arithmetic takes and makes: a number that went through a general register
//                   from each operation to the next would spend more time on the way than in them
//
// The trace is one line, so allocation is one forward pass: every use is known, and when a register is needed the value
// whose next use is farthest away goes to its stack slot (or nowhere, if it can be had again: a constant, a guest
// register as it was).
#include "jit/emit.h"

#if defined(__x86_64__)

#include <asmjit/core.h>
#include <asmjit/x86.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstring>
#include <string>

#include "common/jit/jit_error.h"
#include "e200/machine.h"

namespace sim::e200::jit {

namespace {

using namespace asmjit::x86;
using asmjit::imm;

const Gp kState = rbx;
const Gp kBudget = ebp;
constexpr size_t kPoolSize = 10;
const Gp kPool[kPoolSize] = {esi, edi, r8d, r9d, r10d, r11d, r12d, r13d, r14d, r15d};
constexpr size_t kFirstCalleeSaved = 6;  // r12d..r15d survive a helper call

const Vec kNumbers[] = {xmm2, xmm3, xmm4, xmm5, xmm6, xmm7, xmm8, xmm9, xmm10, xmm11, xmm12, xmm13, xmm14, xmm15};

constexpr int32_t kSpillSlots = 200;
constexpr int32_t kMoveSlots = 40;  // the words', the carry's, and the last two (see their users)
// entry pushes six registers after the return address: 8 mod 16 more makes calls aligned
constexpr int32_t kFrame = (kSpillSlots + kMoveSlots) * 8 + 8;

constexpr int32_t kEntryPhys = int32_t(offsetof(SoftTlbEntry, phys));
constexpr int32_t kEntryTag = int32_t(offsetof(SoftTlbEntry, tag));
constexpr int32_t kEntryHost = int32_t(offsetof(SoftTlbEntry, host));
static_assert(kEntryPhys != kEntryTag);
// An effective address shifted right by kIndexShift and masked is its entry's offset in a set.
constexpr uint32_t kIndexShift = 12 - std::countr_zero(sizeof(SoftTlbEntry));
constexpr uint32_t kIndexMask = uint32_t((kSoftEntries - 1) * sizeof(SoftTlbEntry));
static_assert(std::has_single_bit(sizeof(SoftTlbEntry)) && std::has_single_bit(kSoftEntries) && kSoftEntries > 1);
constexpr uint32_t kPageMask = 0xFFFFF000;

// Where the guest's word `k` (jit/ir.h) is kept.
constexpr int32_t home(unsigned k) {
    switch (k) {
        case kWordLr: return kStateLr;
        case kWordCtr: return kStateCtr;
        case kWordCr: return kStateCr;
        case kWordXer: return kStateXer;
        default: return kStateGpr + int32_t(4 * k);
    }
}

void check(asmjit::Error error, const char* what) {
    if (error != asmjit::Error::kOk) {
        throw sim::jit::JitError(std::string("e200 jit: ") + what + " failed");
    }
}

// An assembler's mistakes (an operand no instruction takes) as exceptions, at the instruction.
class Thrower final : public asmjit::ErrorHandler {
   public:
    void handle_error(asmjit::Error, const char* message, asmjit::BaseEmitter*) override {
        throw sim::jit::JitError(std::string("e200 jit: ") + message);
    }
};

// Puts finished code into the code memory; nullptr if it does not fit.
std::byte* install(sim::jit::CodeMemory& memory, asmjit::CodeHolder& code) {
    check(code.flatten(), "flatten");
    check(code.resolve_cross_section_fixups(), "resolve");
    const size_t size = code.code_size();
    auto scope = memory.make_writable();
    const auto span = scope.allocate(size);
    if (!span) {
        return nullptr;
    }
    std::byte* const runs_at = memory.executable_address(span->data());
    check(code.relocate_to_base(uint64_t(reinterpret_cast<uintptr_t>(runs_at))), "relocate");
    check(code.copy_flattened_data(span->data(), span->size()), "copy");
    return runs_at;
}

constexpr CondCode negate(CondCode cond) {
    return CondCode(uint8_t(cond) ^ 1);
}

uint64_t address_in(const void* p) {
    return uint64_t(reinterpret_cast<uintptr_t>(p));
}

class Emitter {
   public:
    Emitter(const Stubs& stubs, const Layout& layout, const Mode& mode, const Trace& trace, Tier tier, const JumpEntry* jumps,
            const std::vector<Insn>& interpreted)
        : stubs_(stubs), layout_(layout), trace_(trace), nodes_(trace.nodes), tier_(tier), jumps_(jumps),
          interpreted_(interpreted), soft_(layout.soft_tlbs[soft_tlb_index(mode.space)]) {
        code_.init(asmjit::Environment::host());
        code_.set_error_handler(&thrower_);
        code_.attach(&a_);
        check(code_.new_section(asmjit::Out(cold_), ".cold", SIZE_MAX, asmjit::SectionFlags::kExecutable, 1), "section");
        where_.resize(nodes_.size());
    }

    std::unique_ptr<Compiled> run(sim::jit::CodeMemory& memory) {
        find_uses();
        prologue();
        for (at_ = 0; at_ < nodes_.size(); at_++) {
            const Node& n = nodes_[at_];
            if (is_effect(n.op) || needed_[at_]) {
                pinned_ = 0;
                pinned_numbers_ = 0;
                emit(n);
                release_dead();
            }
        }

        std::byte* const base = install(memory, code_);
        if (base == nullptr) {
            return nullptr;
        }
        auto out = std::make_unique<Compiled>();
        out->entry = base;
        out->bytes = code_.code_size();
        for (PendingLink& p : links_) {
            const uint64_t jump = code_.label_offset_from_base(p.after_jump) - 4;
            p.link->jump = reinterpret_cast<uint32_t*>(base + jump);
            out->links.push_back(std::move(p.link));
        }
        return out;
    }

   private:
    // ---------------------------------------------------------------------------------- what is used, and where
    static bool is_effect(IrOp op) {
        switch (op) {
            case IrOp::CheckHost: case IrOp::Load: case IrOp::Store: case IrOp::Zero: case IrOp::SpeArith:
            case IrOp::SpeToInt: case IrOp::SpeTouch: case IrOp::SpeCall: case IrOp::SetState: case IrOp::SetEe:
            case IrOp::Interpret: case IrOp::Guard: case IrOp::GuardSame: case IrOp::End: case IrOp::EndDynamic:
                return true;
            case IrOp::Const: case IrOp::Word: case IrOp::State: case IrOp::Add: case IrOp::Sub: case IrOp::And:
            case IrOp::Or: case IrOp::Xor: case IrOp::Shl: case IrOp::Shr: case IrOp::Sar: case IrOp::Rotl:
            case IrOp::Mul: case IrOp::MulHigh: case IrOp::Divide: case IrOp::LeadingZeros: case IrOp::SignExtend:
            case IrOp::Wide: case IrOp::High: case IrOp::Low: case IrOp::Less: case IrOp::SarCarry: case IrOp::Compare:
            case IrOp::SpeRelation: case IrOp::EntryField: case IrOp::FieldBit: case IrOp::Select: case IrOp::Host:
            case IrOp::SpeFromInt:
                return false;
        }
        return true;
    }
    // Made in an exit from its operands, if only exits want it.
    static bool is_lazy(IrOp op) {
        return op == IrOp::Add || op == IrOp::Less || op == IrOp::SarCarry || op == IrOp::Compare ||
               op == IrOp::SpeRelation || op == IrOp::EntryField;
    }
    // A CR field a guard or a select asks one bit of: its operands do, by the host's flags.
    static bool is_question(IrOp op) {
        return op == IrOp::Compare || op == IrOp::SpeRelation || op == IrOp::EntryField;
    }

    bool is_const(Ref r) const {
        return nodes_[r].op == IrOp::Const;
    }
    uint32_t const_of(Ref r) const {
        return uint32_t(nodes_[r].imm);
    }

    template <class Fn>
    static void refs(const Node& n, Fn&& fn) {
        for (const Ref r : {n.a, n.b, n.c, n.value}) {
            if (r != kNoRef) {
                fn(r);
            }
        }
    }
    // The values the operation itself takes.
    template <class Fn>
    void operands(const Node& n, Fn&& fn) const {
        const bool asks = n.op == IrOp::Guard || n.op == IrOp::Select || n.op == IrOp::FieldBit;
        const Ref question = n.op == IrOp::Select ? n.c : n.a;
        refs(n, [&](Ref r) {
            if (asks && r == question && is_question(nodes_[r].op) && !needed_[r]) {
                refs(nodes_[r], fn);
            } else {
                fn(r);
            }
        });
    }
    // The values the code of an exit takes.
    template <class Fn>
    void exit_leaves(uint16_t exit, Fn&& fn) const {
        if (exit == 0xFFFF) {
            return;
        }
        const Exit& e = trace_.exits[exit];
        const auto leaf = [&](Ref r) {
            if (r == kNoRef) {
                return;
            }
            if (is_lazy(nodes_[r].op) && !needed_[r]) {
                refs(nodes_[r], fn);
            } else {
                fn(r);
            }
        };
        std::ranges::for_each(e.words, leaf);
        std::ranges::for_each(e.fields, leaf);
        for (const Ref r : {e.ca, e.target}) {
            leaf(r);
        }
        for (const Ref r : {e.spe_a, e.spe_b}) {
            if (r != kNoRef) {
                fn(r);
            }
        }
    }

    void find_uses() {
        needed_.assign(nodes_.size(), false);
        uses_.assign(nodes_.size(), {});
        cursor_.assign(nodes_.size(), 0);
        // Backwards, an operation is seen before what it takes: but making a value on the line changes what exits
        // after it take, so until nothing changes.
        for (bool changed = true; changed;) {
            changed = false;
            const auto need = [&](Ref r) {
                if (!needed_[r]) {
                    needed_[r] = true;
                    changed = true;
                }
            };
            for (size_t k = nodes_.size(); k-- > 0;) {
                const Node& n = nodes_[k];
                if (is_effect(n.op) || needed_[k]) {
                    operands(n, need);
                    exit_leaves(n.exit, need);
                    exit_leaves(n.after, need);
                }
            }
        }
        for (size_t k = 0; k < nodes_.size(); k++) {
            const Node& n = nodes_[k];
            if (!is_effect(n.op) && !needed_[k]) {
                continue;
            }
            const auto use = [&](bool hot) {
                return [this, k, hot](Ref o) {
                    if (uses_[o].empty() || uses_[o].back().at != k) {
                        uses_[o].push_back({uint32_t(k), hot});
                    } else if (hot) {
                        uses_[o].back().hot = true;
                    }
                };
            };
            operands(n, use(true));
            exit_leaves(n.exit, use(n.op == IrOp::End || n.op == IrOp::EndDynamic || n.op == IrOp::Interpret));
            exit_leaves(n.after, use(false));
        }
    }

    // ---------------------------------------------------------------------------------- registers
    static constexpr uint32_t kFar = ~0u;
    struct Use {
        uint32_t at;
        bool hot;  // in the line itself, not only in an exit's code
    };
    struct Where {
        int8_t reg = -1;
        int16_t slot = -1;
    };

    // Used after the current operation at all.
    bool live_after(Ref r) const {
        return !uses_[r].empty() && uses_[r].back().at > at_;
    }
    bool live_here(Ref r) const {
        return !uses_[r].empty() && uses_[r].back().at >= at_;
    }
    uint32_t next_hot_use(Ref r) {
        const auto& u = uses_[r];
        uint32_t& c = cursor_[r];
        while (c < u.size() && (u[c].at < at_ || !u[c].hot)) {
            c++;
        }
        return c < u.size() ? u[c].at : kFar;
    }
    bool can_reload(Ref r) const {
        const IrOp op = nodes_[r].op;
        return op == IrOp::Const || op == IrOp::Word || where_[r].slot >= 0;
    }
    static Mem slot(int32_t k, uint32_t size = 4) {
        return Mem(rsp, k * 8, size);
    }
    static Mem move_slot(int32_t k, uint32_t size = 4) {
        return slot(kSpillSlots + k, size);
    }
    static Mem state(int32_t offset, uint32_t size = 4) {
        return Mem(kState, offset, size);
    }
    Mem native(size_t offset, uint32_t size = 4) const {
        return state(layout_.native + int32_t(offset), size);
    }
    // Two of the values are 64 bits wide.
    bool is_wide(Ref r) const {
        return nodes_[r].op == IrOp::Host || nodes_[r].op == IrOp::Wide;
    }
    void spill(Ref r) {
        if (can_reload(r)) {
            return;
        }
        int32_t k = 0;
        while (k < kSpillSlots && slot_owner_[size_t(k)] != kNoRef) {
            k++;
        }
        if (k == kSpillSlots) {
            throw sim::jit::JitError("e200 jit: out of spill slots");
        }
        slot_owner_[size_t(k)] = r;
        where_[r].slot = int16_t(k);
        const Gp& p = kPool[where_[r].reg];
        if (is_wide(r)) {
            a_.mov(slot(k, 8), p.r64());
        } else {
            a_.mov(slot(k), p);
        }
    }
    void unbind(size_t p) {
        where_[owner_[p]].reg = -1;
        owner_[p] = kNoRef;
    }
    size_t take_register() {
        size_t best = kPoolSize;
        uint32_t best_use = 0;
        for (size_t p = kPoolSize; p-- > 0;) {
            if (pinned_ & (1u << p)) {
                continue;
            }
            if (owner_[p] == kNoRef) {
                return p;
            }
            const uint32_t use = next_hot_use(owner_[p]);
            // between values nothing in the line needs again, one that need not be stored
            const bool better = best == kPoolSize || use > best_use ||
                                (use == best_use && can_reload(owner_[p]) && !can_reload(owner_[best]));
            if (better) {
                best = p;
                best_use = use;
            }
        }
        if (best == kPoolSize) {
            throw sim::jit::JitError("e200 jit: every register is pinned");
        }
        spill(owner_[best]);
        unbind(best);
        return best;
    }
    void bind(Ref r, size_t p) {
        owner_[p] = r;
        where_[r].reg = int8_t(p);
        pinned_ |= 1u << p;
    }
    // Loads a value that is not in a register, wherever it is. Never changes the host's flags.
    void fetch(const Gp& to, Ref r) {
        const Node& n = nodes_[r];
        if (where_[r].reg >= 0) {
            const Gp& from = kPool[where_[r].reg];
            if (is_wide(r)) {
                a_.mov(to.r64(), from.r64());
            } else if (to.id() != from.id()) {
                a_.mov(to, from);
            }
        } else if (n.op == IrOp::Const) {
            a_.mov(to, imm(const_of(r)));
        } else if (where_[r].slot >= 0) {
            if (is_wide(r)) {
                a_.mov(to.r64(), slot(where_[r].slot, 8));
            } else {
                a_.mov(to, slot(where_[r].slot));
            }
        } else if (n.op == IrOp::Word) {
            a_.mov(to, state(home(unsigned(n.imm))));
        } else {
            throw sim::jit::JitError("e200 jit: a value is nowhere");
        }
    }
    // The value in a register of the pool, for the rest of this operation.
    Gp use(Ref r) {
        if (where_[r].reg < 0) {
            const size_t p = take_register();
            fetch(kPool[p], r);
            bind(r, p);
        }
        pinned_ |= 1u << where_[r].reg;
        return kPool[where_[r].reg];
    }
    // The register a value is in, or `temporary` after loading it there.
    Gp in_register(Ref r, const Gp& temporary) {
        if (where_[r].reg >= 0) {
            return kPool[where_[r].reg];
        }
        fetch(temporary, r);
        return temporary;
    }
    // A register for the value this operation defines.
    Gp define() {
        const size_t p = take_register();
        bind(Ref(at_), p);
        return kPool[p];
    }
    // The same, already holding `from`: its own register, if this was the last use.
    Gp define_from(Ref from) {
        if (where_[from].reg >= 0 && !live_after(from)) {
            const auto p = size_t(where_[from].reg);
            unbind(p);
            bind(Ref(at_), p);
            return kPool[p];
        }
        if (where_[from].reg >= 0) {
            pinned_ |= 1u << where_[from].reg;
        }
        const size_t p = take_register();
        fetch(kPool[p], from);
        bind(Ref(at_), p);
        return kPool[p];
    }
    void release_dead() {
        for (size_t p = 0; p < kPoolSize; p++) {
            if (owner_[p] != kNoRef && !live_after(owner_[p])) {
                unbind(p);
            }
        }
        for (Ref& r : numbers_) {
            if (r != kNoRef && !live_after(r)) {
                r = kNoRef;
            }
        }
        for (Ref& r : slot_owner_) {
            if (r != kNoRef && !live_after(r)) {
                where_[r].slot = -1;
                r = kNoRef;
            }
        }
    }

    // `x` op r, with r wherever it is
    enum class Alu : uint8_t { Add, Sub, And, Or, Xor, Cmp, Mul };
    void alu(Alu op, const Gp& x, Ref r) {
        const auto go = [&](const auto& y) {
            switch (op) {
                case Alu::Add: a_.add(x, y); return;
                case Alu::Sub: a_.sub(x, y); return;
                case Alu::And: a_.and_(x, y); return;
                case Alu::Or: a_.or_(x, y); return;
                case Alu::Xor: a_.xor_(x, y); return;
                case Alu::Cmp: a_.cmp(x, y); return;
                case Alu::Mul: break;
            }
            if constexpr (std::is_same_v<std::decay_t<decltype(y)>, asmjit::Imm>) {
                a_.imul(x, x, y);
            } else {
                a_.imul(x, y);
            }
        };
        if (is_const(r)) {
            go(imm(const_of(r)));
        } else if (where_[r].reg >= 0) {
            go(kPool[where_[r].reg]);
        } else if (where_[r].slot >= 0) {
            go(slot(where_[r].slot));
        } else if (nodes_[r].op == IrOp::Word) {
            go(state(home(unsigned(nodes_[r].imm))));
        } else {
            throw sim::jit::JitError("e200 jit: an operand is nowhere");
        }
    }

    // ---------------------------------------------------------------------------------- CR fields, and other lazy values
    void compare(const Node& n) {  // uses eax
        const Gp x = in_register(n.a, eax);
        if (is_const(n.b) && const_of(n.b) == 0) {
            a_.test(x, x);
        } else {
            alu(Alu::Cmp, x, n.b);
        }
    }
    // Not in the pool's sense where a value is: the general register, the slot or the guest's word has it too.
    void to_xmm(const Vec& x, Ref r, const Gp& temporary) {
        if (where_[r].reg >= 0) {
            a_.movd(x, kPool[where_[r].reg]);
        } else if (where_[r].slot >= 0) {
            a_.movd(x, slot(where_[r].slot));
        } else if (nodes_[r].op == IrOp::Word) {
            a_.movd(x, state(home(unsigned(nodes_[r].imm))));
        } else {
            fetch(temporary, r);
            a_.movd(x, temporary);
        }
    }
    size_t take_number() {
        size_t best = 0;
        uint32_t best_use = 0;
        for (size_t k = 0; k < std::size(kNumbers); k++) {
            if (numbers_[k] == kNoRef) {
                best = k;
                break;
            }
            const bool pinned = (pinned_numbers_ & (1u << k)) != 0;
            if (const uint32_t next = next_hot_use(numbers_[k]); !pinned && next > best_use) {
                best = k;
                best_use = next;
            }
        }
        pinned_numbers_ |= 1u << best;
        return best;
    }
    // An xmm register with the value; only on the line one is kept there. Uses eax.
    Vec number(Ref r, const Vec& temporary) {
        for (size_t k = 0; k < std::size(kNumbers); k++) {
            if (numbers_[k] == r) {
                pinned_numbers_ |= 1u << k;
                return kNumbers[k];
            }
        }
        if (off_line_) {
            to_xmm(temporary, r, eax);
            return temporary;
        }
        const size_t k = take_number();
        numbers_[k] = r;
        to_xmm(kNumbers[k], r, eax);
        return kNumbers[k];
    }
    Vec define_number() {
        const size_t k = take_number();
        numbers_[k] = Ref(at_);
        return kNumbers[k];
    }
    CondCode relation(const Node& n) {  // uses eax, xmm0 and xmm1
        const Vec x = number(n.a, xmm0);
        const Vec y = number(n.b, xmm1);
        if (Spe(n.imm) == Spe::TstEq) {  // (by flags it would take two)
            if (x.id() != xmm0.id()) {
                a_.movaps(xmm0, x);
            }
            a_.cmpss(xmm0, y, imm(0));
            a_.movd(eax, xmm0);
            a_.test(eax, eax);
            return CondCode::kNZ;
        }
        if (Spe(n.imm) == Spe::TstGt) {
            a_.comiss(x, y);
        } else {
            a_.comiss(y, x);
        }
        return CondCode::kA;
    }
    // Asks for a bit of a CR field; returns the condition that holds when it is 1. Uses eax, xmm0 and xmm1.
    CondCode condition(Ref f, unsigned bit) {
        const Node& n = nodes_[f];
        if (n.op == IrOp::Compare && !needed_[f]) {
            const bool is_signed = n.imm != 0;
            if (bit < 3) {
                compare(n);
            }
            switch (bit) {
                case 0: return is_signed ? CondCode::kL : CondCode::kB;
                case 1: return is_signed ? CondCode::kG : CondCode::kA;
                case 2: return CondCode::kZ;
                default: break;
            }
            a_.test(state(kStateXer), imm(kXerSo));
            return CondCode::kNZ;
        }
        if (n.op == IrOp::SpeRelation && !needed_[f] && bit == 1) {
            return relation(n);
        }
        if (n.op == IrOp::EntryField && !needed_[f]) {
            a_.test(state(kStateCr), imm(0x80000000u >> (4 * unsigned(n.imm) + bit)));
            return CondCode::kNZ;
        }
        if (n.op == IrOp::SpeRelation && !needed_[f]) {
            a_.xor_(eax, eax);
            return CondCode::kNZ;  // (its other bits are 0)
        }
        a_.test(in_register(f, eax), imm(8u >> bit));
        return CondCode::kNZ;
    }
    // A lazy value, made from its operands in eax. Uses edx, xmm0 and xmm1 too.
    void make_lazy(const Node& n) {
        switch (n.op) {
            case IrOp::Add: sum(eax, n.a, n.b, n.imm); return;
            case IrOp::Less:
                alu(Alu::Cmp, in_register(n.a, eax), n.b);
                a_.set(CondCode::kB, al);
                a_.movzx(eax, al);
                return;
            case IrOp::SarCarry: {
                // of a negative number, whether a one is shifted out: b is up to 63, and above 31 one always is
                a_.mov(move_slot(kMoveSlots - 1, 8), rcx);
                fetch(ecx, n.b);
                a_.mov(edx, imm(1));
                a_.shl(rdx, cl);
                a_.sub(rdx, imm(1));
                a_.mov(rcx, move_slot(kMoveSlots - 1, 8));  // (a flag's worth is never in it; exits gather in it)
                fetch(eax, n.a);
                a_.movsxd(rax, eax);
                a_.and_(rdx, rax);
                a_.sar(rax, imm(63));
                a_.and_(rax, rdx);
                a_.set(CondCode::kNZ, al);
                a_.movzx(eax, al);
                return;
            }
            case IrOp::Compare: {
                const bool is_signed = n.imm != 0;
                compare(n);
                // 3 lt + gt + 1 is LT GT EQ as a number, 4, 2 or 1: one of the three always holds
                a_.set(is_signed ? CondCode::kL : CondCode::kB, al);
                a_.set(is_signed ? CondCode::kG : CondCode::kA, dl);
                a_.movzx(eax, al);
                a_.movzx(edx, dl);
                a_.lea(eax, ptr(rax, rax, 1, 1));
                a_.add(eax, edx);
                a_.bt(state(kStateXer), imm(31));  // SO
                a_.adc(eax, eax);
                return;
            }
            case IrOp::SpeRelation: {
                const CondCode cond = relation(n);
                a_.set(cond, al);
                a_.movzx(eax, al);
                a_.shl(eax, imm(2));
                return;
            }
            case IrOp::EntryField:
                a_.mov(eax, state(kStateCr));
                if (n.imm != 7) {
                    a_.shr(eax, imm(28 - 4 * n.imm));
                }
                a_.and_(eax, imm(15));
                return;
            case IrOp::Const: case IrOp::Word: case IrOp::State: case IrOp::Sub: case IrOp::And: case IrOp::Or:
            case IrOp::Xor: case IrOp::Shl: case IrOp::Shr: case IrOp::Sar: case IrOp::Rotl: case IrOp::Mul:
            case IrOp::MulHigh: case IrOp::Divide: case IrOp::LeadingZeros: case IrOp::SignExtend: case IrOp::Wide:
            case IrOp::High: case IrOp::Low: case IrOp::FieldBit: case IrOp::Select: case IrOp::Host:
            case IrOp::CheckHost: case IrOp::Load: case IrOp::Store: case IrOp::Zero: case IrOp::SpeArith:
            case IrOp::SpeFromInt: case IrOp::SpeToInt: case IrOp::SpeTouch: case IrOp::SpeCall: case IrOp::SetState:
            case IrOp::SetEe: case IrOp::Interpret: case IrOp::Guard: case IrOp::GuardSame: case IrOp::End:
            case IrOp::EndDynamic:
                break;
        }
        throw sim::jit::JitError("e200 jit: not a lazy value");
    }
    bool unmade(Ref r) const {
        return is_lazy(nodes_[r].op) && !needed_[r];
    }
    // The value in eax, or the register it is in.
    Gp exit_value(Ref r) {
        if (unmade(r)) {
            make_lazy(nodes_[r]);
            return eax;
        }
        return in_register(r, eax);
    }
    // d = a + b + k, a and b optional. Leaves the host's flags alone. Uses ecx if both have to be loaded.
    void sum(const Gp& d, Ref a, Ref b, int32_t k) {
        if (a == kNoRef) {
            a_.mov(d, imm(uint32_t(k)));
            return;
        }
        if (b == kNoRef) {
            const Gp x = in_register(a, d);
            if (k != 0) {
                a_.lea(d, ptr(x.r64(), k));
            } else if (x.id() != d.id()) {
                a_.mov(d, x);
            }
            return;
        }
        const Gp x = in_register(a, d);
        if (a == b) {
            a_.lea(d, ptr(x.r64(), x.r64(), 0, k));
            return;
        }
        if (where_[b].reg >= 0) {
            a_.lea(d, ptr(x.r64(), kPool[where_[b].reg].r64(), 0, k));
            return;
        }
        // (exits keep something in ecx)
        a_.lea(d, ptr(x.r64(), k));
        alu(Alu::Add, d, b);
    }

    // ---------------------------------------------------------------------------------- ways out
    // Puts the guest's state in memory as the exit has it. Uses eax, ecx and edx.
    void store_guest(const Exit& e) {
        // A value may have to be made from what a register held on entry, which is still in memory only: those that
        // depend on another word about to be overwritten are made first.
        const auto from_home = [&](Ref r, unsigned k) {
            if (nodes_[r].op != IrOp::Word || where_[r].reg >= 0 || where_[r].slot >= 0) {
                return false;
            }
            const auto from = unsigned(nodes_[r].imm);  // (CR and XER are written before the words)
            return from >= kWords || (from != k && e.words[from] != kNoRef);
        };
        const auto at_risk = [&](Ref r, unsigned k) {
            bool found = false;
            if (unmade(r)) {
                refs(nodes_[r], [&](Ref leaf) { found = found || from_home(leaf, k); });
            } else {
                found = from_home(r, k);
            }
            return found;
        };
        std::array<bool, kWords> moved{};
        for (unsigned k = 0; k < kWords; k++) {
            if (e.words[k] != kNoRef && at_risk(e.words[k], k)) {
                a_.mov(move_slot(int32_t(k)), exit_value(e.words[k]));
                moved[k] = true;
            }
        }
        if (e.spe != Spe::None) {
            a_.mov(native(offsetof(Native, spe)), imm(uint32_t(e.spe)));
            a_.mov(native(offsetof(Native, spe_a)), in_register(e.spe_a, eax));
            a_.mov(native(offsetof(Native, spe_b)), in_register(e.spe_b, eax));
        }

        // (a carry out of a sum with what CR was, too)
        const bool move_carry = e.ca != kNoRef && at_risk(e.ca, kWords);
        if (move_carry) {
            a_.mov(move_slot(kWords), exit_value(e.ca));
        }

        // CR, its changed fields gathered in ecx
        uint32_t changed = 0;
        uint32_t constants = 0;
        bool started = false;
        for (unsigned k = 0; k < 8; k++) {
            const Ref f = e.fields[k];
            if (f == kNoRef) {
                continue;
            }
            const uint32_t shift = 28 - 4 * k;
            changed |= 0xFu << shift;
            if (is_const(f)) {
                constants |= const_of(f) << shift;
                continue;
            }
            const Gp v = exit_value(f);
            if (v.id() != eax.id()) {
                a_.mov(eax, v);
            }
            if (shift != 0) {
                a_.shl(eax, imm(shift));
            }
            if (started) {
                a_.or_(ecx, eax);
            } else {
                a_.mov(ecx, eax);
                started = true;
            }
        }
        if (changed == ~0u && !started) {
            a_.mov(state(kStateCr), imm(constants));
        } else if (changed != 0) {
            a_.mov(eax, state(kStateCr));
            a_.and_(eax, imm(~changed));
            if (started) {
                a_.or_(eax, ecx);
            }
            if (constants != 0) {
                a_.or_(eax, imm(constants));
            }
            a_.mov(state(kStateCr), eax);
        }
        if (e.ca != kNoRef) {
            if (move_carry) {
                a_.mov(eax, move_slot(kWords));
            } else if (const Gp v = exit_value(e.ca); v.id() != eax.id()) {
                a_.mov(eax, v);
            }
            a_.shl(eax, imm(29));
            a_.and_(state(kStateXer), imm(~kXerCa));
            a_.or_(state(kStateXer), eax);
        }

        for (unsigned k = 0; k < kWords; k++) {
            const Ref v = e.words[k];
            if (v == kNoRef) {
                continue;
            }
            if (moved[k]) {
                a_.mov(eax, move_slot(int32_t(k)));
                a_.mov(state(home(k)), eax);
            } else if (is_const(v)) {
                a_.mov(state(home(k)), imm(const_of(v)));
            } else {
                a_.mov(state(home(k)), exit_value(v));
            }
        }
    }
    void refund(const Exit& e) {
        const uint32_t back = trace_.cycles - e.cycles;
        if (back != 0) {
            a_.add(kBudget, imm(back));
        }
    }
    void leave_to_engine(uint32_t pc) {
        a_.mov(state(kStatePc), imm(pc));
        a_.jmp(imm(address_in(stubs_.leave)));
    }
    void emit_link(const Exit& e) {
        auto link = std::make_unique<Link>();
        link->target = e.pc;
        link->tier = tier_;
        link->branch = e.branch;
        link->taken = e.taken;
        const asmjit::Label after = a_.new_label();
        a_.mov(rax, imm(address_in(link.get())));
        a_.dec(Mem(rax, int32_t(offsetof(Link, count)), 4));
        a_.jz(after);
        // jmp rel32, to the next instruction until it is patched. Written as bytes: the assembler would shorten it.
        static constexpr uint8_t kJump[5] = {0xE9, 0, 0, 0, 0};
        check(a_.embed(kJump, sizeof(kJump)), "embed");
        a_.bind(after);
        a_.mov(native(offsetof(Native, link), 8), rax);
        leave_to_engine(e.pc);
        links_.push_back({std::move(link), after});
    }
    void emit_exit(uint16_t exit) {
        const Exit& e = trace_.exits[exit];
        if (e.kind == ExitKind::Dynamic) {
            // (read before the guest's words are written: it may be one of them)
            a_.mov(move_slot(kMoveSlots - 2), exit_value(e.target));
        }
        store_guest(e);
        refund(e);
        switch (e.kind) {
            case ExitKind::Link: emit_link(e); return;
            case ExitKind::Bail:
                a_.mov(native(offsetof(Native, bailed)), imm(1));
                leave_to_engine(e.pc);
                return;
            case ExitKind::Event: leave_to_engine(e.pc); return;
            case ExitKind::Dynamic: break;
        }
        a_.mov(eax, move_slot(kMoveSlots - 2));
        a_.and_(eax, imm(~3u));
        a_.mov(ecx, eax);
        a_.shr(ecx, imm(2));
        a_.and_(ecx, imm(kJumpEntries - 1));
        static_assert(sizeof(JumpEntry) == 16);
        a_.shl(ecx, imm(4));
        a_.mov(rdx, imm(address_in(jumps_)));
        a_.add(rdx, rcx);
        const asmjit::Label none = a_.new_label();
        a_.cmp(Mem(rdx, int32_t(offsetof(JumpEntry, pc)), 4), eax);
        a_.jne(none);
        a_.jmp(Mem(rdx, int32_t(offsetof(JumpEntry, entry)), 8));
        a_.bind(none);
        a_.mov(state(kStatePc), eax);
        a_.jmp(imm(address_in(stubs_.leave)));
    }
    template <class Fn>
    void off_line(Fn&& fn) {
        check(a_.section(cold_), "section");
        off_line_ = true;
        fn();
        off_line_ = false;
        check(a_.section(code_.text_section()), "section");
    }
    // Jumps to the exit's code, out of line, if `cond` holds.
    void exit_if(CondCode cond, uint16_t exit) {
        const asmjit::Label out = a_.new_label();
        a_.j(cond, out);
        off_line([&] {
            a_.bind(out);
            emit_exit(exit);
        });
    }

    void prologue() {
        const asmjit::Label no_time = a_.new_label();
        a_.sub(kBudget, imm(trace_.cycles));
        a_.js(no_time);
        off_line([&] {
            a_.bind(no_time);
            a_.add(kBudget, imm(trace_.cycles));
            leave_to_engine(trace_.head);
        });
    }

    // ---------------------------------------------------------------------------------- calls
    // Off the line, a call that leaves every register as it was but for eax, ecx and edx: the line need not give any up.
    // `arguments` sets the call's up from edx on, `result` takes rax; the machine is the first and the stub's business.
    template <class Arguments>
    void call_keeping(void* stub, Arguments&& arguments) {
        const auto in_use = [this](size_t p) {
            return owner_[p] != kNoRef && owner_[p] != Ref(at_) && live_here(owner_[p]);
        };
        for (size_t p = 0; p < kFirstCalleeSaved; p++) {
            if (in_use(p)) {
                a_.mov(move_slot(int32_t(p), 8), kPool[p].r64());
            }
        }
        arguments();
        a_.call(imm(address_in(stub)));
        for (size_t p = 0; p < kFirstCalleeSaved; p++) {
            if (in_use(p)) {
                a_.mov(kPool[p].r64(), move_slot(int32_t(p), 8));
            }
        }
        for (size_t k = 0; k < std::size(kNumbers); k++) {
            if (numbers_[k] != kNoRef && numbers_[k] != Ref(at_)) {
                to_xmm(kNumbers[k], numbers_[k], ecx);
            }
        }
    }
    void left_after(const Gp& to, const Node& n) {
        a_.lea(to, ptr(rbp, int32_t(trace_.cycles - n.cycles)));
    }
    // After a helper: out, before the instruction or after it, if it said so. The rest of rax is its value.
    void obey(const Node& n) {
        const asmjit::Label on = a_.new_label();
        const asmjit::Label leave = a_.new_label();
        a_.mov(rdx, rax);
        a_.shr(rdx, imm(32));
        a_.jz(on);
        a_.test(edx, imm(uint32_t(kRefused >> 32)));
        a_.jz(leave);
        emit_exit(n.exit);
        a_.bind(leave);
        emit_exit(n.after);
        a_.bind(on);
    }

    // The way of an access whose Host is 0.
    void slow_access(const Node& n, const asmjit::Label& slow, const asmjit::Label& done, const Gp* result) {
        off_line([&] {
            a_.bind(slow);
            call_keeping(result != nullptr ? stubs_.load : stubs_.store, [&] {
                // the address first, while everything is still where it was
                sum(eax, n.a, n.b, n.imm);
                if (result == nullptr) {
                    fetch(edx, n.value);
                    if (n.reversed) {
                        a_.bswap(edx);
                        if (n.size == 2) {
                            a_.shr(edx, imm(16));
                        }
                    }
                    a_.mov(r8d, edx);
                }
                a_.mov(esi, eax);
                a_.mov(edx, imm(n.size));
                left_after(ecx, n);
                a_.mov(state(kStatePc), imm(n.pc));
            });
            if (result == nullptr) {
                obey(n);
                a_.jmp(done);
                return;
            }
            if (n.reversed) {
                a_.mov(*result, eax);
                a_.bswap(*result);
                if (n.size == 2) {
                    a_.shr(*result, imm(16));
                }
            } else if (n.algebraic) {
                a_.movsx(*result, ax);
            } else {
                a_.mov(*result, eax);
            }
            obey(n);
            a_.jmp(done);
        });
    }

    // ---------------------------------------------------------------------------------- memory
    void emit_host(const Node& n) {
        const asmjit::Label none = a_.new_label();
        const asmjit::Label done = a_.new_label();
        for (const Ref r : {n.a, n.b}) {
            if (r != kNoRef) {
                use(r);
            }
        }
        const Gp d = define();
        const int32_t set = soft_ + int32_t(n.write ? offsetof(SoftTlb, write) : offsetof(SoftTlb, read));
        if (n.write) {
            a_.cmp(state(kStateReserved, 1), imm(0));
            a_.jne(none);
        }
        // One compare tells that the entry is this page's and that the last byte is in it too: it is the first byte's
        // entry, and can only hold a page of that index, which the next page has not.
        if (n.a == kNoRef) {
            const auto first = uint32_t(n.imm);
            const auto entry = int32_t((first >> kIndexShift) & kIndexMask);
            a_.cmp(state(set + entry + kEntryTag), imm((first + n.aux - 1) & kPageMask));
            a_.jne(none);
            a_.mov(d.r64(), state(set + entry + kEntryHost, 8));
            if ((first & ~kPageMask) != 0) {
                a_.add(d.r64(), imm(first & ~kPageMask));
            }
        } else {
            sum(eax, n.a, n.b, n.imm);
            a_.mov(edx, eax);
            a_.shr(edx, imm(kIndexShift));
            a_.and_(edx, imm(kIndexMask));
            a_.lea(ecx, ptr(rax, int32_t(n.aux - 1)));
            a_.and_(ecx, imm(kPageMask));
            a_.cmp(ecx, Mem(kState, rdx, 0, set + kEntryTag, 4));
            a_.jne(none);
            a_.and_(eax, imm(~kPageMask));
            a_.add(rax, Mem(kState, rdx, 0, set + kEntryHost, 8));
            a_.mov(d.r64(), rax);
        }
        a_.bind(done);
        off_line([&] {
            a_.bind(none);
            a_.xor_(d, d);
            a_.jmp(done);
        });
    }
    Mem through(const Node& n, const Gp& host) const {
        return Mem(host.r64(), int32_t(uint32_t(n.imm) - uint32_t(nodes_[n.c].imm)), n.size);
    }
    void emit_load(const Node& n) {
        const asmjit::Label slow = a_.new_label();
        const asmjit::Label done = a_.new_label();
        const Gp h = use(n.c);
        const Gp d = define();
        if (!n.sure) {
            a_.test(h.r64(), h.r64());
            a_.jz(slow);
        }
        const Mem from = through(n, h);
        if (n.size == 4) {
            a_.mov(d, from);
            if (!n.reversed) {
                a_.bswap(d);
            }
        } else if (n.size == 1 || n.reversed) {
            a_.movzx(d, from);
        } else {
            a_.movzx(d, from);
            a_.bswap(d);
            if (n.algebraic) {
                a_.sar(d, imm(16));
            } else {
                a_.shr(d, imm(16));
            }
        }
        a_.bind(done);
        if (!n.sure) {
            slow_access(n, slow, done, &d);
        }
    }
    void emit_store(const Node& n) {
        const asmjit::Label slow = a_.new_label();
        const asmjit::Label done = a_.new_label();
        const Gp h = use(n.c);
        if (!n.sure) {
            a_.test(h.r64(), h.r64());
            a_.jz(slow);
        }
        const Mem to = through(n, h);
        if (is_const(n.value)) {
            const uint32_t v = const_of(n.value);
            if (n.size == 1) {
                a_.mov(to, imm(int32_t(int8_t(uint8_t(v)))));
            } else if (n.size == 2) {
                a_.mov(to, imm(int32_t(int16_t(n.reversed ? uint16_t(v) : std::byteswap(uint16_t(v))))));
            } else {
                a_.mov(to, imm(int32_t(n.reversed ? v : std::byteswap(v))));
            }
        } else if (n.size == 1 || n.reversed) {
            const Gp v = in_register(n.value, eax);
            a_.mov(to, n.size == 1 ? v.r8() : n.size == 2 ? v.r16() : v);
        } else {
            fetch(eax, n.value);
            a_.bswap(eax);
            if (n.size == 2) {
                a_.shr(eax, imm(16));
                a_.mov(to, ax);
            } else {
                a_.mov(to, eax);
            }
        }
        a_.bind(done);
        if (!n.sure) {
            slow_access(n, slow, done, nullptr);
        }
    }

    // ---------------------------------------------------------------------------------- the SPE
    // rax = the function's value, SPEFSCR updated. Off the line.
    void call_spe(const Node& n) {
        call_keeping(stubs_.spe, [&] {
            fetch(edx, n.b);
            fetch(esi, n.a);  // (what was in esi has been saved: b, if it was there, is read already)
            a_.mov(ecx, imm(uint32_t(n.imm)));
        });
    }
    // To `slow` if r is infinite, not a number, denormal or the smallest normal number -- or, with those, zero.
    void check_result(const Gp& r, const asmjit::Label& slow) {
        a_.lea(eax, ptr(r.r64(), r.r64(), 0, -0x01000001));
        a_.cmp(eax, imm(0xFDFFFFFF));
        a_.jae(slow);
    }
    void emit_arithmetic_spe(const Node& n) {
        const auto op = Spe(n.imm);
        const asmjit::Label slow = a_.new_label();
        const asmjit::Label done = a_.new_label();
        const Vec x = number(n.a, xmm0);
        const Vec y = number(n.b, xmm1);
        for (const Ref r : {n.a, n.b}) {  // (for the way off the line)
            if (where_[r].reg >= 0) {
                pinned_ |= 1u << where_[r].reg;
            }
        }
        const Gp d = define();
        const Vec z = define_number();
        a_.movaps(z, x);
        if (op == Spe::Add) {
            a_.addss(z, y);
        } else if (op == Spe::Sub) {
            a_.subss(z, y);
        } else if (op == Spe::Mul) {
            a_.mulss(z, y);
        } else {
            if (!n.sure) {  // a number divided by infinity is zero, which looks like any other
                a_.movd(eax, y);
                a_.add(eax, eax);
                a_.cmp(eax, imm(0xFF000000));
                a_.jae(slow);
            }
            a_.divss(z, y);
        }
        a_.movd(d, z);
        check_result(d, slow);
        a_.bind(done);
        off_line([&] {
            a_.bind(slow);
            if (op != Spe::Div) {
                // A zero is right if it is exact: a factor was zero, or the terms cancel
                const asmjit::Label call = a_.new_label();
                a_.lea(eax, ptr(d.r64(), d.r64()));
                a_.test(eax, eax);
                a_.jnz(call);
                fetch(eax, n.a);
                fetch(ecx, n.b);
                if (op == Spe::Mul) {
                    a_.add(eax, eax);
                    a_.jz(done);
                    a_.add(ecx, ecx);
                    a_.jz(done);
                } else {
                    a_.xor_(eax, ecx);
                    a_.add(eax, eax);
                    a_.jz(done);
                }
                a_.bind(call);
            }
            call_spe(n);
            a_.mov(d, eax);
            a_.movd(z, d);
            a_.jmp(done);
        });
    }
    void emit_to_integer(const Node& n) {
        const auto op = Spe(n.imm);
        const asmjit::Label slow = a_.new_label();
        const asmjit::Label done = a_.new_label();
        const Vec x = number(n.b, xmm0);
        if (where_[n.b].reg >= 0) {
            pinned_ |= 1u << where_[n.b].reg;
        }
        const Gp d = define();
        if (op == Spe::Ctsi || op == Spe::Ctsiz) {
            if (op == Spe::Ctsi) {
                a_.cvtss2si(d, x);
            } else {
                a_.cvttss2si(d, x);
            }
            a_.cmp(d, imm(0x80000000));  // what does not fit gives this too
            a_.je(slow);
        } else {
            if (op == Spe::Ctui) {
                a_.cvtss2si(rax, x);
            } else {
                a_.cvttss2si(rax, x);
            }
            a_.mov(d, eax);
            a_.shr(rax, imm(32));
            a_.jnz(slow);
        }
        a_.bind(done);
        off_line([&] {
            a_.bind(slow);
            call_spe(n);
            a_.mov(d, eax);
            a_.jmp(done);
        });
    }
    void emit_touch(const Node& n) {
        const asmjit::Label slow = a_.new_label();
        const asmjit::Label done = a_.new_label();
        std::vector<Ref> checked;
        if (n.expect) {
            checked.push_back(n.a);
        }
        if (n.sure && !(n.expect && n.a == n.b)) {
            checked.push_back(n.b);
        }
        std::vector<asmjit::Label> odd;
        std::vector<asmjit::Label> fine;
        for (const Ref r : checked) {
            use(r);  // (all of them before the first jump past one)
        }
        for (const Ref r : checked) {
            const Gp x = use(r);
            odd.push_back(a_.new_label());
            fine.push_back(a_.new_label());
            a_.lea(eax, ptr(x.r64(), x.r64(), 0, -0x01000000));
            a_.cmp(eax, imm(0xFE000000));
            a_.jae(odd.back());
            a_.bind(fine.back());
        }
        a_.bind(done);
        off_line([&] {
            for (size_t k = 0; k < checked.size(); k++) {
                a_.bind(odd[k]);
                a_.cmp(eax, imm(0xFF000000));  // zero
                a_.je(fine[k]);
                a_.jmp(slow);
            }
            a_.bind(slow);
            call_spe(n);
            a_.jmp(done);
        });
    }

    // ---------------------------------------------------------------------------------- operations
    void emit_logic(const Node& n, Alu op) {
        Ref a = n.a;
        Ref b = n.b;
        // the operand that dies here gives its register
        if (!is_const(b) && op != Alu::Sub && where_[a].reg >= 0 && live_after(a) && where_[b].reg >= 0 && !live_after(b)) {
            std::swap(a, b);
        }
        if (is_const(b)) {
            const uint32_t k = const_of(b);
            if (op == Alu::And && (k == 0xFF || k == 0xFFFF) && where_[a].reg >= 0) {
                const Gp x = use(a);
                const Gp d = live_after(a) ? define() : define_from(a);
                if (k == 0xFF) {
                    a_.movzx(d, x.r8());
                } else {
                    a_.movzx(d, x.r16());
                }
                return;
            }
            const Gp d = define_from(a);
            if (op == Alu::Xor && k == ~0u) {
                a_.not_(d);
            } else {
                alu(op, d, b);
            }
            return;
        }
        if (where_[b].reg >= 0) {
            pinned_ |= 1u << where_[b].reg;
        }
        const Gp d = define_from(a);
        alu(op, d, a == b ? Ref(at_) : b);
    }
    void emit_shift(const Node& n) {
        const bool counted = is_const(n.b);
        if (counted) {
            const uint32_t k = const_of(n.b);
            const Gp d = define_from(n.a);
            if (n.op == IrOp::Shl) {
                a_.shl(d, imm(k));
            } else if (n.op == IrOp::Shr) {
                a_.shr(d, imm(k));
            } else if (n.op == IrOp::Sar) {
                a_.sar(d, imm(std::min(k, 31u)));
            } else {
                a_.rol(d, imm(k & 31));
            }
            return;
        }
        fetch(ecx, n.b);
        const Gp d = define_from(n.a);
        // in 64 bits, where a count of 32 to 63 is no special case
        if (n.op == IrOp::Shl) {
            a_.shl(d.r64(), cl);
            a_.mov(d, d);
        } else if (n.op == IrOp::Shr) {
            a_.shr(d.r64(), cl);
        } else if (n.op == IrOp::Sar) {
            a_.movsxd(d.r64(), d);
            a_.sar(d.r64(), cl);
            a_.mov(d, d);
        } else {
            a_.rol(d, cl);
        }
    }
    void emit_multiply_high(const Node& n) {
        if (n.imm != 0) {
            fetch(eax, n.a);
            fetch(ecx, n.b);
            const Gp d = define();
            a_.movsxd(rax, eax);
            a_.movsxd(rcx, ecx);
            a_.imul(rax, rcx);
            a_.shr(rax, imm(32));
            a_.mov(d, eax);
            return;
        }
        fetch(ecx, n.b);
        const Gp d = define_from(n.a);
        a_.imul(d.r64(), rcx);
        a_.shr(d.r64(), imm(32));
    }
    void emit_divide(const Node& n) {
        const asmjit::Label odd = a_.new_label();
        const asmjit::Label done = a_.new_label();
        fetch(ecx, n.b);
        fetch(eax, n.a);
        const Gp d = define();
        if (n.imm != 0) {
            a_.lea(edx, ptr(rcx, 1));
            a_.cmp(edx, imm(1));
            a_.jbe(odd);  // by 0 or -1
            a_.cdq();
            a_.idiv(ecx);
        } else {
            a_.test(ecx, ecx);
            a_.jz(odd);
            a_.xor_(edx, edx);
            a_.div(ecx);
        }
        a_.mov(d, eax);
        a_.bind(done);
        off_line([&] {
            a_.bind(odd);
            if (n.imm != 0) {
                const asmjit::Label zero = a_.new_label();
                a_.mov(d, imm(0x7FFFFFFF));
                a_.test(ecx, ecx);
                a_.jz(zero);
                a_.neg(eax);
                a_.cmovno(d, eax);
                a_.jmp(done);
                a_.bind(zero);
                a_.sar(eax, imm(31));
                a_.xor_(d, eax);
                a_.jmp(done);
            } else {
                a_.mov(d, imm(~0u));
                a_.jmp(done);
            }
        });
    }
    void emit_interpret(const Node& n) {
        // what the line still wants (a constant) is had again; all else went to memory
        store_guest(trace_.exits[n.exit]);
        for (size_t p = 0; p < kPoolSize; p++) {
            if (owner_[p] != kNoRef) {
                if (live_after(owner_[p]) && !can_reload(owner_[p])) {
                    throw sim::jit::JitError("e200 jit: a value outlives an interpreted instruction");
                }
                unbind(p);
            }
        }
        numbers_ = none<std::size(kNumbers)>();
        const Insn& in = interpreted_[n.aux];
        a_.mov(state(kStatePc), imm(n.pc));
        a_.mov(rsi, imm(address_in(&in)));
        a_.mov(edx, imm(cost_of(in)));
        left_after(ecx, n);
        a_.call(imm(address_in(stubs_.step)));
        const asmjit::Label out = a_.new_label();
        a_.test(rax, rax);
        a_.jnz(out);
        off_line([&] {
            a_.bind(out);
            a_.jmp(imm(address_in(stubs_.leave_as_is)));
        });
    }

    void emit(const Node& n) {
        switch (n.op) {
            case IrOp::Const: case IrOp::Word: return;  // made where they are used
            case IrOp::State: a_.mov(define(), state(n.imm)); return;
            case IrOp::Add: {
                if (n.b == kNoRef && where_[n.a].reg >= 0 && !live_after(n.a)) {
                    a_.add(define_from(n.a), imm(n.imm));
                    return;
                }
                for (const Ref r : {n.a, n.b}) {
                    if (r != kNoRef && where_[r].reg >= 0) {
                        pinned_ |= 1u << where_[r].reg;
                    }
                }
                // (it may take the register of an operand that dies)
                Gp d;
                if (where_[n.a].reg >= 0 && !live_after(n.a)) {
                    const Gp x = kPool[where_[n.a].reg];
                    if (n.a == n.b) {
                        a_.lea(x, ptr(x.r64(), x.r64(), 0, n.imm));
                    } else if (where_[n.b].reg >= 0) {
                        a_.lea(x, ptr(x.r64(), kPool[where_[n.b].reg].r64(), 0, n.imm));
                    } else {
                        alu(Alu::Add, x, n.b);
                        if (n.imm != 0) {
                            a_.add(x, imm(n.imm));
                        }
                    }
                    define_from(n.a);
                    return;
                }
                d = define();
                sum(d, n.a, n.b, n.imm);
                return;
            }
            case IrOp::Sub: emit_logic(n, Alu::Sub); return;
            case IrOp::And: emit_logic(n, Alu::And); return;
            case IrOp::Or: emit_logic(n, Alu::Or); return;
            case IrOp::Xor: emit_logic(n, Alu::Xor); return;
            case IrOp::Mul: emit_logic(n, Alu::Mul); return;
            case IrOp::Shl: case IrOp::Shr: case IrOp::Sar: case IrOp::Rotl: emit_shift(n); return;
            case IrOp::MulHigh: emit_multiply_high(n); return;
            case IrOp::Divide: emit_divide(n); return;
            case IrOp::LeadingZeros: {
                // (not lzcnt: a host without it runs bsr, and says nothing)
                fetch(ecx, n.a);
                const Gp d = define();
                a_.mov(eax, imm(63));
                a_.bsr(d, ecx);
                a_.cmovz(d, eax);
                a_.xor_(d, imm(31));
                return;
            }
            case IrOp::SignExtend: {
                const Gp x = use(n.a);
                const Gp d = live_after(n.a) ? define() : define_from(n.a);
                if (n.imm == 8) {
                    a_.movsx(d, x.r8());
                } else {
                    a_.movsx(d, x.r16());
                }
                return;
            }
            case IrOp::Wide: {
                fetch(eax, n.a);
                fetch(ecx, n.b);
                fetch(edx, n.c);
                const Gp d = define();
                a_.add(rax, rcx);
                a_.lea(d.r64(), ptr(rax, rdx));
                return;
            }
            case IrOp::Low: {
                const Gp x = use(n.a);
                const Gp d = live_after(n.a) ? define() : define_from(n.a);
                a_.mov(d, x);
                return;
            }
            case IrOp::High: {
                fetch(eax, n.a);
                const Gp d = define();
                a_.shr(rax, imm(32));
                a_.mov(d, eax);
                return;
            }
            case IrOp::Less: case IrOp::SarCarry: case IrOp::Compare: case IrOp::SpeRelation: case IrOp::EntryField: {
                make_lazy(n);
                a_.mov(define(), eax);
                return;
            }
            case IrOp::FieldBit: {
                const CondCode cond = condition(n.a, unsigned(n.imm));
                a_.set(cond, al);
                a_.movzx(define(), al);
                return;
            }
            case IrOp::Select: {
                // (registers first: getting one never changes the host's flags, but it may need eax)
                const Gp yes = use(n.a);
                bool asked = false;  // the condition is about b, whose register it cannot take then
                refs(nodes_[n.c], [&](Ref r) { asked = asked || r == n.b; });
                Gp d;
                if (asked) {
                    const Gp no = use(n.b);
                    d = define();
                    a_.mov(d, no);
                } else {
                    d = define_from(n.b);
                }
                const CondCode cond = condition(n.c, unsigned(n.imm));
                a_.cmov(cond, d, yes);
                return;
            }
            case IrOp::Host: emit_host(n); return;
            case IrOp::CheckHost: {
                const Gp h = use(n.a);
                a_.test(h.r64(), h.r64());
                exit_if(CondCode::kZ, n.exit);
                if (n.aux != 0) {
                    sum(eax, n.b, n.c, n.imm);
                    a_.test(eax, imm(n.aux - 1));
                    exit_if(CondCode::kNZ, n.exit);
                }
                return;
            }
            case IrOp::Load: emit_load(n); return;
            case IrOp::Store: emit_store(n); return;
            case IrOp::Zero: {
                const Gp h = use(n.c);
                const int32_t at = int32_t(uint32_t(n.imm) - uint32_t(nodes_[n.c].imm));
                a_.xorps(xmm0, xmm0);
                a_.movups(Mem(h.r64(), at, 16), xmm0);
                a_.movups(Mem(h.r64(), at + 16, 16), xmm0);
                return;
            }
            case IrOp::SpeArith: emit_arithmetic_spe(n); return;
            case IrOp::SpeToInt: emit_to_integer(n); return;
            case IrOp::SpeTouch: emit_touch(n); return;
            case IrOp::SpeFromInt: {
                const Vec z = define_number();
                a_.xorps(z, z);
                fetch(eax, n.b);
                if (Spe(n.imm) == Spe::Cfsi) {
                    a_.cvtsi2ss(z, eax);
                } else {
                    a_.cvtsi2ss(z, rax);
                }
                a_.movd(define(), z);
                return;
            }
            case IrOp::SpeCall: {
                const Gp d = define();
                call_spe(n);
                a_.mov(d, eax);
                a_.shr(rax, imm(32));
                exit_if(CondCode::kNZ, n.after);
                return;
            }
            case IrOp::SetState: a_.mov(state(n.imm), in_register(n.a, eax)); return;
            case IrOp::SetEe: {
                fetch(eax, n.a);
                a_.and_(eax, imm(kMsrEe));
                a_.and_(state(offsetof(CpuState, msr)), imm(~kMsrEe));
                a_.or_(state(offsetof(CpuState, msr)), eax);
                if (is_const(n.a) && (const_of(n.a) & kMsrEe) == 0) {
                    return;
                }
                // what waits for it: the interrupt controller's request, or the decrementer's
                const asmjit::Label off = a_.new_label();
                a_.test(eax, eax);
                a_.jz(off);
                a_.mov(eax, state(offsetof(CpuState, tsr)));
                a_.and_(eax, imm(kTsrDis));
                a_.or_(al, state(layout_.external_input, 1));
                a_.test(eax, eax);
                exit_if(CondCode::kNZ, n.after);
                a_.bind(off);
                return;
            }
            case IrOp::Interpret: emit_interpret(n); return;
            case IrOp::Guard: {
                if (is_const(n.a)) {  // (never what the builder expected, or it would not be here)
                    const asmjit::Label out = a_.new_label();
                    a_.jmp(out);
                    off_line([&] {
                        a_.bind(out);
                        emit_exit(n.exit);
                    });
                    return;
                }
                const CondCode cond = condition(n.a, unsigned(n.imm));
                exit_if(n.expect ? negate(cond) : cond, n.exit);
                return;
            }
            case IrOp::GuardSame:
                fetch(eax, n.a);
                a_.and_(eax, imm(~3u));
                a_.cmp(eax, imm(n.aux));
                exit_if(CondCode::kNZ, n.exit);
                return;
            case IrOp::End: case IrOp::EndDynamic: emit_exit(n.exit); return;
        }
    }
    struct PendingLink {
        std::unique_ptr<Link> link;
        asmjit::Label after_jump;
    };

    const Stubs& stubs_;
    const Layout& layout_;
    const Trace& trace_;
    const std::vector<Node>& nodes_;
    const Tier tier_;
    const JumpEntry* const jumps_;
    const std::vector<Insn>& interpreted_;
    const int32_t soft_;  // the software TLB's set
    Thrower thrower_;
    asmjit::CodeHolder code_;
    Assembler a_;
    asmjit::Section* cold_ = nullptr;
    std::vector<PendingLink> links_;

    size_t at_ = 0;  // the operation being emitted
    std::vector<bool> needed_;
    std::vector<std::vector<Use>> uses_;
    std::vector<uint32_t> cursor_;
    std::vector<Where> where_;
    std::array<Ref, kPoolSize> owner_ = none<kPoolSize>();
    std::array<Ref, size_t(kSpillSlots)> slot_owner_ = none<size_t(kSpillSlots)>();
    uint32_t pinned_ = 0;  // the pool registers this operation is using
    std::array<Ref, std::size(kNumbers)> numbers_ = none<std::size(kNumbers)>();  // the values also in xmm registers
    uint32_t pinned_numbers_ = 0;
    bool off_line_ = false;

    template <size_t N>
    static std::array<Ref, N> none() {
        std::array<Ref, N> out{};
        out.fill(kNoRef);
        return out;
    }
};

}  // namespace

Stubs emit_stubs(sim::jit::CodeMemory& memory, const Layout& layout, const HelperTable& helpers, Machine* machine) {
    Thrower thrower;
    asmjit::CodeHolder code;
    code.init(asmjit::Environment::host());
    code.set_error_handler(&thrower);
    Assembler a(&code);
    const Gp saved[6] = {rbx, rbp, r12, r13, r14, r15};
    const auto native = [&](size_t offset, uint32_t size) { return Mem(kState, layout.native + int32_t(offset), size); };

    // void enter(CpuState* rdi, int64_t budget rsi, void* where rdx)
    for (const Gp& r : saved) {
        a.push(r);
    }
    a.sub(rsp, imm(kFrame));
    a.mov(kState, rdi);
    a.mov(kBudget, esi);
    a.stmxcsr(native(offsetof(Native, host_mxcsr), 4));
    a.ldmxcsr(native(offsetof(Native, guest_mxcsr), 4));
    a.jmp(rdx);

    const asmjit::Label leave = a.new_label();
    a.bind(leave);
    a.movsxd(rax, kBudget);
    a.mov(rcx, native(offsetof(Native, entry_limit), 8));
    a.sub(rcx, rax);
    a.mov(Mem(kState, kStateCycles, 8), rcx);
    const asmjit::Label leave_as_is = a.new_label();
    a.bind(leave_as_is);
    a.ldmxcsr(native(offsetof(Native, host_mxcsr), 4));
    a.add(rsp, imm(kFrame));
    for (size_t k = 6; k-- > 0;) {
        a.pop(saved[k]);
    }
    a.ret();

    // called with the stack 0 mod 16
    const auto helper = [&](auto function) {
        const asmjit::Label at = a.new_label();
        a.bind(at);
        uint64_t address = 0;
        static_assert(sizeof(function) == sizeof(address));
        std::memcpy(&address, &function, sizeof(address));
        a.sub(rsp, imm(8));
        a.ldmxcsr(native(offsetof(Native, host_mxcsr), 4));
        a.mov(rdi, imm(uint64_t(reinterpret_cast<uintptr_t>(machine))));
        a.mov(rax, imm(address));
        a.call(rax);
        a.ldmxcsr(native(offsetof(Native, guest_mxcsr), 4));
        a.add(rsp, imm(8));
        a.ret();
        return at;
    };
    const asmjit::Label load = helper(helpers.load);
    const asmjit::Label store = helper(helpers.store);
    const asmjit::Label spe = helper(helpers.spe);
    const asmjit::Label step = helper(helpers.step);

    std::byte* const base = install(memory, code);
    if (base == nullptr) {
        throw sim::jit::JitError("e200 jit: no room for the entry code");
    }
    const auto at = [&](const asmjit::Label& l) { return base + code.label_offset_from_base(l); };
    Stubs out;
    std::memcpy(&out.enter, &base, sizeof(base));
    out.leave = at(leave);
    out.leave_as_is = at(leave_as_is);
    out.load = at(load);
    out.store = at(store);
    out.spe = at(spe);
    out.step = at(step);
    return out;
}

std::unique_ptr<Compiled> emit_trace(sim::jit::CodeMemory& memory, const Stubs& stubs, const Layout& layout,
                                     const Mode& mode, Trace trace, Tier tier, const JumpEntry* jumps) {
    std::vector<Insn> interpreted = std::move(trace.interpreted);
    std::unique_ptr<Compiled> out = Emitter(stubs, layout, mode, trace, tier, jumps, interpreted).run(memory);
    if (out) {
        out->interpreted = std::move(interpreted);  // (the elements stay where they are)
    }
    return out;
}

}  // namespace sim::e200::jit

#else

#include "common/jit/jit_error.h"

namespace sim::e200::jit {

// No backend for this host: the machine never asks for a trace (kHostHasTraces).
Stubs emit_stubs(sim::jit::CodeMemory&, const Layout&, const HelperTable&, Machine*) {
    throw sim::jit::JitError("e200 jit: no trace backend for this host");
}
std::unique_ptr<Compiled> emit_trace(sim::jit::CodeMemory&, const Stubs&, const Layout&, const Mode&, Trace, Tier,
                                     const JumpEntry*) {
    return nullptr;
}

}  // namespace sim::e200::jit

#endif
