// x86-64, System V ABI. Registers while native code runs:
//
//   rbx             Core, whose first bytes are the guest's data space
//   ebp             the budget: cycles left before the limit, less what the running trace is charged for already
//   eax, ecx, edx   temporaries
//   the ten others  values of the trace (kPool), 8- or 16-bit, zero-extended
//
// The trace is one line, so allocation is one forward pass: every use is known, and when a register is needed the value
// whose next use is farthest away goes to its stack slot (or nowhere, if it can be had again: a constant, a guest
// register as it was on entry).
//
// The host's flags are tracked as if they were a register: `ef_` says which operation they came from, so a branch right
// after a compare is one jump, and an exit right after one needs no second compare.
#include "jit/emit.h"

#if defined(__x86_64__)

#include <asmjit/core.h>
#include <asmjit/x86.h>

#include <algorithm>
#include <cstring>
#include <optional>

#include "common/jit/jit_error.h"

namespace sim::avr::jit {

namespace {

using namespace asmjit::x86;
using asmjit::imm;

const Gp kCore = rbx;
const Gp kBudget = ebp;
constexpr size_t kPoolSize = 10;
const Gp kPool[kPoolSize] = {esi, edi, r8d, r9d, r10d, r11d, r12d, r13d, r14d, r15d};
constexpr size_t kFirstCalleeSaved = 6;  // r12d..r15d survive a helper call

constexpr int32_t kSpillSlots = 160;
constexpr int32_t kMoveSlots = 32;
// entry pushes six registers after the return address: 8 mod 16 more makes calls aligned
constexpr int32_t kFrame = (kSpillSlots + kMoveSlots) * 4 + 8;

constexpr auto kOffCycles = int32_t(offsetof(Core, s) + offsetof(CpuState, cycles));
constexpr auto kOffWdr = int32_t(offsetof(Core, s) + offsetof(CpuState, wdr_at));
constexpr auto kOffPc = int32_t(offsetof(Core, s) + offsetof(CpuState, pc));
constexpr auto kOffGate = int32_t(offsetof(Core, write_gate));
constexpr auto kOffQuiet = int32_t(offsetof(Core, quiet_bits));
constexpr auto kOffLines = int32_t(offsetof(Core, irq_lines));
constexpr auto kOffFlash = int32_t(offsetof(Core, flash));
constexpr auto kOffJit = int32_t(offsetof(Core, jit));
constexpr auto kOffEntryLimit = kOffJit + int32_t(offsetof(Core::Jit, entry_limit));
constexpr auto kOffLink = kOffJit + int32_t(offsetof(Core::Jit, link));
constexpr auto kOffBailed = kOffJit + int32_t(offsetof(Core::Jit, bailed));
constexpr auto kOffRead = kOffJit + int32_t(offsetof(Core::Jit, read));
constexpr auto kOffWrite = kOffJit + int32_t(offsetof(Core::Jit, write));
constexpr auto kOffWriteBit = kOffJit + int32_t(offsetof(Core::Jit, write_bit));
constexpr auto kOffEntry = kOffJit + int32_t(offsetof(Core::Jit, entry));
constexpr auto kOffFlags = kOffJit + int32_t(offsetof(Core::Jit, flags));

void check(asmjit::Error error, const char* what) {
    if (error != asmjit::Error::kOk) {
        throw sim::jit::JitError(std::string("avr jit: ") + what + " failed");
    }
}

// An assembler's mistakes (an operand no instruction takes) as exceptions, at the instruction.
class Thrower final : public asmjit::ErrorHandler {
   public:
    void handle_error(asmjit::Error, const char* message, asmjit::BaseEmitter*) override {
        throw sim::jit::JitError(std::string("avr jit: ") + message);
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

class Emitter {
   public:
    Emitter(const Stubs& stubs, const Core& core, const Trace& trace, Tier tier)
        : stubs_(stubs), core_(core), trace_(trace), nodes_(trace.nodes), tier_(tier) {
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
        for (const PendingLink& p : links_) {
            const uint64_t jump = code_.label_offset_from_base(p.after_jump) - 4;
            p.link->jump = reinterpret_cast<uint32_t*>(base + jump);
        }
        for (PendingLink& p : links_) {
            out->links.push_back(std::move(p.link));
        }
        return out;
    }

   private:
    // ---------------------------------------------------------------------------------- what is used, and where
    static bool is_effect(IrOp op) {
        switch (op) {
            case IrOp::Store: case IrOp::WriteDevice: case IrOp::WriteBit: case IrOp::SetBits: case IrOp::ClearBits:
            case IrOp::SregStore: case IrOp::SetT: case IrOp::Wdr: case IrOp::Check: case IrOp::CheckGate:
            case IrOp::CheckIrq: case IrOp::Guard: case IrOp::GuardWord: case IrOp::End: case IrOp::EndDynamic:
            case IrOp::ReadDevice:  // reading a device can change it
            case IrOp::SregValue:   // and this one stores SREG
                return true;
            case IrOp::Const: case IrOp::Reg: case IrOp::Sp: case IrOp::Add: case IrOp::Sub: case IrOp::And:
            case IrOp::Or: case IrOp::Xor: case IrOp::Shr1: case IrOp::Sar1: case IrOp::Shl1: case IrOp::Ror:
            case IrOp::Swap: case IrOp::Pair: case IrOp::Lo: case IrOp::Hi: case IrOp::Mul: case IrOp::Bld:
            case IrOp::Load: case IrOp::Lpm:
                return false;
        }
        return true;
    }

    bool is_const(Ref r) const {
        return nodes_[r].op == IrOp::Const;
    }
    uint32_t const_of(Ref r) const {
        return uint32_t(nodes_[r].imm);
    }

    // The values the flags of the Add or Sub `n` are computed from, when the host's flags no longer hold them. Not
    // always its operands: with the result at hand (it usually is some guest register's value) the first operand need
    // not be kept, being the result with the second taken back.
    template <class Fn>
    void arithmetic_leaves(Ref n, Fn&& fn) const {
        const Node& x = nodes_[n];
        if (x.carry.kind != FlagKind::None) {
            fn(x.a);
            fn(x.b);
            fn(n);
        } else if (from_operands(n)) {
            fn(x.a);
            fn(x.b);
        } else {
            fn(n);
            fn(x.b);
        }
    }
    // Whether arithmetic_leaves gives the operands (true) or the result and the second operand.
    bool from_operands(Ref n) const {
        const Node& x = nodes_[n];
        return (x.compare && !needed_[n]) || is_const(x.a);
    }
    template <class Fn>
    void flag_leaves(const Flag& f, Fn&& fn) const {
        switch (f.kind) {
            case FlagKind::None: case FlagKind::Memory: case FlagKind::Const: return;
            case FlagKind::Bit:
                if (f.a != kNoRef) {
                    fn(f.a);
                }
                return;
            case FlagKind::Zero: case FlagKind::Sign:
                if (nodes_[f.a].op == IrOp::Sub && nodes_[f.a].compare && !needed_[f.a] &&
                    nodes_[f.a].carry.kind == FlagKind::None) {
                    arithmetic_leaves(f.a, fn);
                } else {
                    fn(f.a);
                }
                return;
            case FlagKind::Carry: case FlagKind::Half: case FlagKind::Overflow: case FlagKind::Less:
                arithmetic_leaves(f.a, fn);
                return;
            case FlagKind::SignXorBit0:
                fn(f.a);
                fn(f.b);
                return;
        }
    }
    // The value an exit takes a register from: half of a wide value nobody else wanted halved is taken from the whole.
    Ref exit_source(Ref v) const {
        const Node& n = nodes_[v];
        return (n.op == IrOp::Lo || n.op == IrOp::Hi) && !needed_[v] ? n.a : v;
    }
    template <class Fn>
    void exit_leaves(const Node& n, Fn&& fn) const {
        const Exit& e = trace_.exits[n.exit];
        for (const Flag& f : e.flags) {
            flag_leaves(f, fn);
        }
        if (n.op == IrOp::SregValue) {
            return;  // the flags are all it stores
        }
        for (const Ref r : e.regs) {
            if (r != kNoRef) {
                fn(exit_source(r));
            }
        }
        if (e.sp != kNoRef) {
            fn(e.sp);
        }
    }
    template <class Fn>
    void operands(const Node& n, Fn&& fn) const {
        if (n.a != kNoRef) {
            fn(n.a);
        }
        if (n.b != kNoRef) {
            fn(n.b);
        }
        flag_leaves(n.carry, fn);
    }

    void mark(Ref r) {
        std::vector<Ref> work{r};
        while (!work.empty()) {
            const Ref v = work.back();
            work.pop_back();
            if (needed_[v]) {
                continue;
            }
            needed_[v] = true;
            operands(nodes_[v], [&](Ref o) { work.push_back(o); });
        }
    }
    void find_uses() {
        needed_.assign(nodes_.size(), false);
        uses_.assign(nodes_.size(), {});
        cursor_.assign(nodes_.size(), 0);
        for (const Node& n : nodes_) {
            if (is_effect(n.op)) {
                operands(n, [this](Ref o) { mark(o); });
            }
        }
        // Marking one value can change what an exit takes another from (exit_source, from_operands), never the reverse,
        // so this settles.
        for (bool changed = true; changed;) {
            changed = false;
            const auto count = std::ranges::count(needed_, true);
            for (const Node& n : nodes_) {
                if (is_effect(n.op)) {
                    operands(n, [this](Ref o) { mark(o); });
                    if (n.exit != 0xFFFF) {
                        exit_leaves(n, [this](Ref o) { mark(o); });
                    }
                }
            }
            changed = std::ranges::count(needed_, true) != count;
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
            if (n.exit != 0xFFFF) {
                exit_leaves(n, use(n.op == IrOp::SregValue || n.op == IrOp::End || n.op == IrOp::EndDynamic));
            }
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
        return op == IrOp::Const || op == IrOp::Reg || op == IrOp::Sp || where_[r].slot >= 0;
    }
    static Mem slot(int32_t k, uint32_t size = 4) {
        return Mem(rsp, k * 4, size);
    }
    static Mem data(int32_t address, uint32_t size) {
        return Mem(kCore, address, size);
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
            throw sim::jit::JitError("avr jit: out of spill slots");
        }
        slot_owner_[size_t(k)] = r;
        where_[r].slot = int16_t(k);
        a_.mov(slot(k), kPool[where_[r].reg]);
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
            throw sim::jit::JitError("avr jit: every register is pinned");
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
            a_.mov(to, kPool[where_[r].reg]);
        } else if (n.op == IrOp::Const) {
            a_.mov(to, imm(const_of(r)));
        } else if (where_[r].slot >= 0) {
            a_.mov(to, slot(where_[r].slot));
        } else if (n.op == IrOp::Reg) {
            a_.movzx(to, data(n.imm, 1));
        } else if (n.op == IrOp::Sp) {
            a_.movzx(to, data(kSpl, 2));
        } else {
            throw sim::jit::JitError("avr jit: a value is nowhere");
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
        for (Ref& r : slot_owner_) {
            if (r != kNoRef && !live_after(r)) {
                where_[r].slot = -1;
                r = kNoRef;
            }
        }
    }
    static Gp sized(const Gp& r, bool wide) {
        return wide ? r.r16() : r.r8();
    }

    // ---------------------------------------------------------------------------------- flags
    enum class Ef : uint8_t {
        None,
        Arithmetic,  // of the Add or Sub ef_of_
        Logic,       // ZF and SF of the value ef_of_, OF clear
        ShiftedOut,  // ZF of the value ef_of_, CF the bit 0 of ef_from_
    };
    void ef_none() {
        ef_ = Ef::None;
    }
    void ef_set(Ef kind, Ref of, Ref from = kNoRef) {
        ef_ = kind;
        ef_of_ = of;
        ef_from_ = from;
    }
    bool ef_is(Ef kind, Ref of) const {
        return ef_ == kind && ef_of_ == of;
    }

    // op `x`, r with r anywhere: a register, a constant or memory
    enum class Alu : uint8_t { Add, Sub, Cmp, Adc, Sbb };
    void alu(Alu op, const Gp& x, Ref r, bool wide) {
        const auto go = [&](const auto& y) {
            const Gp d = sized(x, wide);
            switch (op) {
                case Alu::Add: a_.add(d, y); return;
                case Alu::Sub: a_.sub(d, y); return;
                case Alu::Cmp: a_.cmp(d, y); return;
                case Alu::Adc: a_.adc(d, y); return;
                case Alu::Sbb: a_.sbb(d, y); return;
            }
        };
        if (is_const(r)) {
            go(imm(wide ? int32_t(int16_t(uint16_t(const_of(r)))) : int32_t(int8_t(uint8_t(const_of(r))))));
        } else if (where_[r].reg >= 0) {
            go(sized(kPool[where_[r].reg], wide));
        } else if (where_[r].slot >= 0) {
            go(slot(where_[r].slot, wide ? 2 : 1));
        } else if (nodes_[r].op == IrOp::Reg || nodes_[r].op == IrOp::Sp) {
            go(data(nodes_[r].op == IrOp::Sp ? int32_t(kSpl) : nodes_[r].imm, wide ? 2 : 1));
        } else {
            throw sim::jit::JitError("avr jit: an operand is nowhere");
        }
    }

    // The host's flags as the Add or Sub `n` leaves them, from its leaves. Uses eax and ecx.
    void flags_of(Ref n) {
        if (ef_is(Ef::Arithmetic, n)) {
            return;
        }
        const Node& x = nodes_[n];
        const bool sub = x.op == IrOp::Sub;
        if (x.carry.kind != FlagKind::None) {
            // the carry that went in is what a + b falls short of the result by (or a - b exceeds it by)
            fetch(eax, sub ? x.a : n);
            alu(Alu::Sub, eax, sub ? x.b : x.a, x.wide);
            alu(Alu::Sub, eax, sub ? n : x.b, x.wide);
            a_.bt(eax, imm(0));
            fetch(ecx, x.a);
            alu(sub ? Alu::Sbb : Alu::Adc, ecx, x.b, x.wide);
        } else if (from_operands(n)) {
            if (sub && where_[x.a].reg >= 0) {
                alu(Alu::Cmp, kPool[where_[x.a].reg], x.b, x.wide);
            } else {
                fetch(eax, x.a);
                alu(sub ? Alu::Cmp : Alu::Add, eax, x.b, x.wide);
            }
        } else {
            fetch(eax, n);
            alu(sub ? Alu::Add : Alu::Sub, eax, x.b, x.wide);
            alu(sub ? Alu::Cmp : Alu::Add, eax, x.b, x.wide);
        }
        ef_set(Ef::Arithmetic, n);
    }
    void test_value(Ref v) {
        const bool wide = nodes_[v].wide;
        if (where_[v].reg >= 0) {
            const Gp r = sized(kPool[where_[v].reg], wide);
            a_.test(r, r);
        } else {
            fetch(eax, v);
            a_.test(sized(eax, wide), sized(eax, wide));
        }
        ef_set(Ef::Logic, v);
    }
    // Zero and Sign, of a value or of a compare that has none
    void zero_and_sign(Ref v) {
        if (ef_is(Ef::Arithmetic, v) || ef_is(Ef::Logic, v)) {
            return;
        }
        const Node& n = nodes_[v];
        if (n.op == IrOp::Sub && n.compare && !needed_[v] && n.carry.kind == FlagKind::None) {
            flags_of(v);
        } else {
            test_value(v);
        }
    }

    // Leaves the flag in the host's flags; returns the condition that holds when it is 1. Uses eax and ecx.
    CondCode condition(const Flag& f) {
        switch (f.kind) {
            case FlagKind::Memory:
                a_.test(data(kSreg, 1), imm(1u << f.bit));
                ef_none();
                return CondCode::kNZ;
            case FlagKind::Bit: {
                if (f.a == kNoRef) {
                    a_.test(data(kSreg, 1), imm(1u << f.bit));
                    ef_none();
                    return CondCode::kNZ;
                }
                if (ef_ == Ef::ShiftedOut && ef_from_ == f.a && f.bit == 0) {
                    return CondCode::kB;
                }
                Gp r = eax;
                if (where_[f.a].reg >= 0) {
                    r = kPool[where_[f.a].reg];
                } else {
                    fetch(eax, f.a);
                }
                if (f.bit < 8) {
                    a_.test(r.r8(), imm(1u << f.bit));
                } else {
                    a_.test(r, imm(1u << f.bit));
                }
                ef_none();
                return CondCode::kNZ;
            }
            case FlagKind::Zero:
                if (ef_is(Ef::ShiftedOut, f.a)) {
                    return CondCode::kZ;
                }
                zero_and_sign(f.a);
                return CondCode::kZ;
            case FlagKind::Sign: zero_and_sign(f.a); return CondCode::kS;
            case FlagKind::Carry: flags_of(f.a); return CondCode::kB;
            case FlagKind::Overflow: flags_of(f.a); return CondCode::kO;
            case FlagKind::Less: flags_of(f.a); return CondCode::kL;
            case FlagKind::Half: half(f.a); return CondCode::kNZ;
            case FlagKind::SignXorBit0:
                fetch(eax, f.a);
                a_.shr(eax, imm(7));
                fetch(ecx, f.b);
                a_.xor_(eax, ecx);
                a_.test(al, imm(1));
                ef_none();
                return CondCode::kNZ;
            case FlagKind::Const:
                a_.mov(eax, imm(f.bit));
                a_.test(eax, eax);
                ef_none();
                return CondCode::kNZ;
            case FlagKind::None: break;
        }
        throw sim::jit::JitError("avr jit: not a flag");
    }
    // H of `n`, as NZ: the carry into bit 4 of the byte that sets it, which is the high one of a wide operation, where
    // the host's AF is the low one's.
    void half(Ref n) {
        const Node& x = nodes_[n];
        if (!x.wide) {
            flags_of(n);
            a_.lahf();
            a_.test(ah, imm(0x10));
        } else {
            // a ^ b ^ result; whichever of a and the result is not a leaf follows from the other two
            const bool sub = x.op == IrOp::Sub;
            const bool operands_known = from_operands(n) || x.carry.kind != FlagKind::None;
            fetch(eax, operands_known ? x.a : n);
            fetch(ecx, x.b);
            a_.mov(edx, eax);
            if (x.carry.kind != FlagKind::None) {
                fetch(edx, n);
            } else if (operands_known == sub) {
                a_.sub(edx, ecx);
            } else {
                a_.add(edx, ecx);
            }
            a_.xor_(eax, ecx);
            a_.xor_(eax, edx);
            a_.test(eax, imm(0x1000));
        }
        ef_none();
    }
    // The flag as the host's carry. What it clobbers besides eax and ecx: edx.
    void to_carry(const Flag& f) {
        switch (f.kind) {
            case FlagKind::Const:
                if (f.bit) {
                    a_.stc();
                } else {
                    a_.clc();
                }
                return;
            case FlagKind::Memory: a_.bt(data(kSreg, 4), imm(f.bit)); return;
            case FlagKind::Bit:
                if (f.a == kNoRef) {
                    a_.bt(data(kSreg, 4), imm(f.bit));
                } else if (ef_ != Ef::ShiftedOut || ef_from_ != f.a || f.bit != 0) {
                    if (where_[f.a].reg >= 0) {
                        a_.bt(kPool[where_[f.a].reg], imm(f.bit));
                    } else {
                        fetch(eax, f.a);
                        a_.bt(eax, imm(f.bit));
                    }
                }
                return;
            case FlagKind::Carry: flags_of(f.a); return;
            case FlagKind::Zero: case FlagKind::Sign: case FlagKind::Half: case FlagKind::Overflow:
            case FlagKind::Less: case FlagKind::SignXorBit0:
                a_.set(condition(f), al);
                a_.add(al, imm(-1));
                return;
            case FlagKind::None: break;
        }
        throw sim::jit::JitError("avr jit: not a carry");
    }

    // SREG's arithmetic bits for the flags that are not in memory already, in edx; returns their mask (0: nothing to
    // do). Uses eax and ecx too.
    uint8_t gather_flags(const std::array<Flag, kFlags>& flags) {
        uint8_t changed = 0;
        uint8_t constants = 0;
        for (unsigned f = 0; f < kFlags; f++) {
            if (flags[f].kind != FlagKind::Memory) {
                changed = uint8_t(changed | (1u << f));
            }
            if (flags[f].kind == FlagKind::Const && flags[f].bit) {
                constants = uint8_t(constants | (1u << f));
            }
        }
        uint8_t left = changed;
        for (unsigned f = 0; f < kFlags; f++) {
            if (flags[f].kind == FlagKind::Const) {
                left = uint8_t(left & ~(1u << f));
            }
        }
        bool started = false;
        const auto collect = [&] {  // into edx from eax
            if (started) {
                a_.or_(edx, eax);
            } else {
                a_.mov(edx, eax);
                started = true;
            }
        };
        const auto from_host = [&](uint8_t mask) {
            a_.lahf();
            a_.set(CondCode::kO, al);
            a_.movzx(eax, ax);
            a_.movzx(eax, Mem(kCore, rax, 0, kOffFlags, 1));
            if (mask != sreg::kArithmetic) {
                a_.and_(eax, imm(mask));
            }
            collect();
            ef_none();
            left = uint8_t(left & ~mask);
        };
        // the flags an Add or Sub gives, together
        const auto arithmetic_mask = [&](Ref n) {
            uint8_t mask = 0;
            for (unsigned f = 0; f < kFlags; f++) {
                const Flag& x = flags[f];
                if (x.a != n || !(left & (1u << f))) {
                    continue;
                }
                // Only the recipe that belongs in this bit: S after a logic instruction is N, where the host's
                // flags of the subtraction the value came from would give N ^ V.
                static constexpr FlagKind kOwn[kFlags] = {FlagKind::Carry,    FlagKind::Zero, FlagKind::Sign,
                                                          FlagKind::Overflow, FlagKind::Less, FlagKind::Half};
                const bool from_it = x.kind == kOwn[f] && !(x.kind == FlagKind::Half && nodes_[n].wide);
                if (from_it) {
                    mask = uint8_t(mask | (1u << f));
                }
            }
            return mask;
        };
        const auto take_arithmetic = [&](Ref n) {
            const uint8_t mask = arithmetic_mask(n);
            flags_of(n);
            from_host(mask);
        };
        // what the host's flags hold right now first
        if (ef_ == Ef::Arithmetic && arithmetic_mask(ef_of_) != 0) {
            take_arithmetic(ef_of_);
        }
        const auto logic_mask = [&](Ref v) {
            uint8_t mask = 0;
            for (unsigned f = 0; f < kFlags; f++) {
                const Flag& x = flags[f];
                if ((left & (1u << f)) && x.a == v &&
                    ((x.kind == FlagKind::Zero && f == kFlagZ) ||
                     (x.kind == FlagKind::Sign && (f == kFlagN || (f == kFlagS && flags[kFlagV].kind == FlagKind::Const &&
                                                                   !flags[kFlagV].bit))))) {
                    mask = uint8_t(mask | (1u << f));
                }
            }
            return mask;
        };
        if (ef_ == Ef::Logic && logic_mask(ef_of_) != 0) {
            from_host(logic_mask(ef_of_));
        }
        for (const unsigned f : {kFlagC, kFlagH, kFlagV, kFlagS}) {
            const Flag& x = flags[f];
            if ((left & (1u << f)) && (x.kind == FlagKind::Carry || x.kind == FlagKind::Overflow || x.kind == FlagKind::Less ||
                                       (x.kind == FlagKind::Half && !nodes_[x.a].wide))) {
                take_arithmetic(x.a);
            }
        }
        for (const unsigned f : {kFlagN, kFlagZ}) {
            const Flag& x = flags[f];
            if ((left & (1u << f)) && (x.kind == FlagKind::Zero || x.kind == FlagKind::Sign)) {
                zero_and_sign(x.a);
                from_host(ef_ == Ef::Arithmetic ? arithmetic_mask(x.a) : logic_mask(x.a));
            }
        }
        for (unsigned f = 0; f < kFlags; f++) {
            if ((left & (1u << f)) == 0) {
                continue;
            }
            // a shift gives C, V and S the same recipe: computed once
            uint8_t same = 0;
            for (unsigned g = f; g < kFlags; g++) {
                if ((left & (1u << g)) && flags[g] == flags[f]) {
                    same = uint8_t(same | (1u << g));
                }
            }
            left = uint8_t(left & ~same);
            const bool wide_half = flags[f].kind == FlagKind::Half;  // which needs edx
            if (wide_half && started) {
                a_.mov(move_slot(0), edx);
            }
            const CondCode cond = condition(flags[f]);
            a_.set(cond, al);
            a_.movzx(eax, al);
            if (wide_half && started) {
                a_.mov(edx, move_slot(0));
            }
            if (same != (1u << f)) {
                a_.neg(eax);
                a_.and_(eax, imm(same));
            } else if (f != 0) {
                a_.shl(eax, imm(f));
            }
            collect();
            ef_none();  // what the next condition might still have found there is gone
        }
        ef_none();
        if (!started) {
            a_.mov(edx, imm(constants));
        } else if (constants != 0) {
            a_.or_(edx, imm(constants));
        }
        return changed;
    }
    static Mem move_slot(int32_t k) {
        return slot(kSpillSlots + k);
    }
    // SREG in memory brought up to date; its value is left in eax if `value`.
    void store_flags(const std::array<Flag, kFlags>& flags, bool value) {
        const uint8_t mask = gather_flags(flags);
        if (mask != 0 || value) {
            a_.movzx(eax, data(kSreg, 1));
        }
        if (mask != 0) {
            a_.and_(eax, imm(uint8_t(~mask)));
            a_.or_(eax, edx);
            a_.mov(data(kSreg, 1), al);
        }
    }

    // ---------------------------------------------------------------------------------- ways out
    void store_guest(const Exit& e) {
        store_flags(e.flags, false);

        // A register that takes over another's entry value reads it from memory; fetch those first whose home is about
        // to be overwritten.
        std::array<int32_t, 32> moved{};
        moved.fill(-1);
        const auto from_memory = [&](Ref r) {
            return r != kNoRef && nodes_[r].op == IrOp::Reg && where_[r].reg < 0 && where_[r].slot < 0;
        };
        for (size_t r = 0; r < 32; r++) {
            if (from_memory(e.regs[r]) && e.regs[size_t(nodes_[e.regs[r]].imm)] != kNoRef) {
                a_.movzx(eax, data(nodes_[e.regs[r]].imm, 1));
                a_.mov(move_slot(int32_t(r)), eax);
                moved[r] = int32_t(r);
            }
        }
        for (size_t r = 0; r < 32; r++) {
            const Ref v = e.regs[r];
            if (v == kNoRef) {
                continue;
            }
            const auto home = int32_t(r);
            const Node& n = nodes_[v];
            const Ref above = r < 31 ? e.regs[r + 1] : kNoRef;
            if (n.op == IrOp::Const) {
                if (above != kNoRef && is_const(above)) {
                    a_.mov(data(home, 2), imm(int32_t(int16_t(uint16_t(const_of(v) | (const_of(above) << 8))))));
                    r++;
                } else {
                    a_.mov(data(home, 1), imm(int32_t(int8_t(uint8_t(const_of(v))))));
                }
                continue;
            }
            if (moved[r] >= 0) {
                a_.mov(eax, move_slot(moved[r]));
                a_.mov(data(home, 1), al);
                continue;
            }
            const Ref source = exit_source(v);
            if (source != v && n.op == IrOp::Lo && above != kNoRef && nodes_[above].op == IrOp::Hi &&
                exit_source(above) == source) {
                const Gp w = in_register(source, eax);
                a_.mov(data(home, 2), w.r16());
                r++;
                continue;
            }
            if (source != v && n.op == IrOp::Hi) {
                fetch(eax, source);
                a_.shr(eax, imm(8));
                a_.mov(data(home, 1), al);
                continue;
            }
            const Gp b = in_register(source, eax);
            a_.mov(data(home, 1), b.r8());
        }
        if (e.sp != kNoRef) {
            if (is_const(e.sp)) {
                a_.mov(data(kSpl, 2), imm(int32_t(int16_t(uint16_t(const_of(e.sp))))));
            } else {
                a_.mov(data(kSpl, 2), in_register(e.sp, eax).r16());
            }
        }
    }
    // The register a value is in, or `temporary` after loading it there.
    Gp in_register(Ref r, const Gp& temporary) {
        if (where_[r].reg >= 0) {
            return kPool[where_[r].reg];
        }
        fetch(temporary, r);
        return temporary;
    }
    void refund(const Exit& e) {
        const int32_t back = int32_t(trace_.cycles) - int32_t(e.cycles);
        if (back != 0) {
            a_.add(kBudget, imm(back));
        }
    }
    void leave_to_engine(uint16_t pc) {
        a_.mov(Mem(kCore, kOffPc, 4), imm(pc));
        a_.jmp(imm(uint64_t(reinterpret_cast<uintptr_t>(stubs_.leave))));
    }
    void emit_link(uint16_t target) {
        auto link = std::make_unique<Link>();
        link->target = target;
        link->tier = tier_;
        // jmp rel32, to the next instruction until it is patched. Written as bytes: the assembler would shorten it.
        static constexpr uint8_t kJump[5] = {0xE9, 0, 0, 0, 0};
        check(a_.embed(kJump, sizeof(kJump)), "embed");
        const asmjit::Label after = a_.new_label();
        a_.bind(after);
        a_.mov(rax, imm(uint64_t(reinterpret_cast<uintptr_t>(link.get()))));
        a_.mov(Mem(kCore, kOffLink, 8), rax);
        leave_to_engine(target);
        links_.push_back({std::move(link), after});
    }
    void emit_exit(const Exit& e) {
        store_guest(e);
        refund(e);
        switch (e.kind) {
            case ExitKind::Link: emit_link(e.pc); return;
            case ExitKind::Bail:
                a_.mov(Mem(kCore, kOffBailed, 1), imm(1));
                leave_to_engine(e.pc);
                return;
            case ExitKind::Event: leave_to_engine(e.pc); return;
            case ExitKind::Dynamic: break;
        }
        throw sim::jit::JitError("avr jit: a dynamic exit off the line");
    }
    // Jumps to the exit's code, out of line, if `cond` holds.
    void exit_if(CondCode cond, uint16_t exit) {
        const asmjit::Label out = a_.new_label();
        a_.j(cond, out);
        off_line(out, trace_.exits[exit]);
    }
    void off_line(const asmjit::Label& label, const Exit& e) {
        const Ef ef = ef_;
        const Ref ef_of = ef_of_;
        const Ref ef_from = ef_from_;
        check(a_.section(cold_), "section");
        a_.bind(label);
        emit_exit(e);
        check(a_.section(code_.text_section()), "section");
        ef_set(ef, ef_of, ef_from);
    }

    void prologue() {
        const asmjit::Label no_time = a_.new_label();
        a_.sub(kBudget, imm(trace_.cycles));
        a_.js(no_time);
        check(a_.section(cold_), "section");
        a_.bind(no_time);
        a_.add(kBudget, imm(trace_.cycles));
        leave_to_engine(trace_.head);
        check(a_.section(code_.text_section()), "section");
    }

    // rax = the guest's cycle count `cycles` into the trace
    void guest_cycles(uint32_t cycles) {
        a_.lea(ecx, ptr(rbp, int32_t(trace_.cycles - cycles)));
        a_.mov(rax, Mem(kCore, kOffEntryLimit, 8));
        a_.sub(rax, rcx);
        ef_none();
    }

    // A device access: everything that must survive the call is put out of its reach.
    void call_device(const Node& n, int32_t helper, Ref value) {
        for (size_t p = 0; p < kFirstCalleeSaved; p++) {
            if (owner_[p] != kNoRef && uses_[owner_[p]].back().at >= at_) {
                spill(owner_[p]);
            }
        }
        guest_cycles(n.cycles);
        a_.mov(Mem(kCore, kOffCycles, 8), rax);
        if (value != kNoRef) {
            fetch(edx, value);
        }
        for (size_t p = 0; p < kFirstCalleeSaved; p++) {
            if (owner_[p] != kNoRef) {
                unbind(p);
            }
        }
        a_.mov(esi, imm(n.imm));
        a_.mov(rdi, kCore);
        a_.call(Mem(kCore, helper, 8));
        ef_none();
    }

    // SBI or CBI on a device's register: two writes to memory if the bit is quiet, else the call, off the line and with
    // every register put back, so that the line need not give any up.
    void write_bit(const Node& n) {
        const asmjit::Label call = a_.new_label();
        const asmjit::Label out = a_.new_label();
        const asmjit::Label done = a_.new_label();
        const auto mask = uint8_t(1u << n.aux);
        a_.test(Mem(kCore, kOffQuiet + (n.expect ? 0x100 : 0) + n.imm, 1), imm(int32_t(int8_t(mask))));
        a_.jz(call);
        for (const int32_t address : {n.imm, n.imm - 2}) {
            if (n.expect) {
                a_.or_(data(address, 1), imm(int32_t(int8_t(mask))));
            } else {
                a_.and_(data(address, 1), imm(int32_t(int8_t(uint8_t(~mask)))));
            }
        }
        a_.bind(done);
        ef_none();

        check(a_.section(cold_), "section");
        a_.bind(call);
        const auto in_use = [this](size_t p) { return owner_[p] != kNoRef && uses_[owner_[p]].back().at >= at_; };
        for (size_t p = 0; p < kFirstCalleeSaved; p++) {
            if (in_use(p)) {
                a_.mov(move_slot(int32_t(p)), kPool[p]);
            }
        }
        guest_cycles(n.cycles);
        a_.mov(Mem(kCore, kOffCycles, 8), rax);
        a_.mov(ecx, imm(n.expect ? 1 : 0));
        a_.mov(edx, imm(n.aux));
        a_.mov(esi, imm(n.imm));
        a_.mov(rdi, kCore);
        a_.call(Mem(kCore, kOffWriteBit, 8));
        for (size_t p = 0; p < kFirstCalleeSaved; p++) {
            if (in_use(p)) {
                a_.mov(kPool[p], move_slot(int32_t(p)));
            }
        }
        a_.test(eax, eax);
        a_.jnz(out);
        a_.jmp(done);
        a_.bind(out);
        emit_exit(trace_.exits[n.exit]);
        check(a_.section(code_.text_section()), "section");
        ef_none();
    }

    // ---------------------------------------------------------------------------------- operations
    Mem operand_address(const Node& n, uint32_t size) {
        if (n.a == kNoRef) {
            return data(n.imm, size);
        }
        return Mem(kCore, use(n.a).r64(), 0, n.imm, size);
    }

    void emit_arithmetic(const Node& n) {
        const bool sub = n.op == IrOp::Sub;
        const bool with_carry = n.carry.kind != FlagKind::None;
        Ref a = n.a;
        Ref b = n.b;
        if (!sub && is_const(a)) {
            std::swap(a, b);
        }
        // a second operand that lives on: its register must not become the result's
        if (!is_const(b)) {
            use(b);
        }
        // (Where the operands are one value, the result's register, holding it, stands for the second: it may have been
        // the operand's own.)
        if (with_carry) {
            use(a);
            to_carry(n.carry);
            const Gp d = define_from(a);
            alu(sub ? Alu::Sbb : Alu::Adc, d, a == b ? Ref(at_) : b, n.wide);
            ef_set(Ef::Arithmetic, Ref(at_));
            return;
        }
        // An address calculation, whose flags nobody asks for and whose constant would need a 16-bit immediate (slow to
        // decode): LEA leaves the host's flags alone, too.
        if (n.wide && is_const(b) && !flags_wanted(Ref(at_)) && where_[a].reg >= 0) {
            const Gp from = use(a);
            const int32_t k = int16_t(uint16_t(const_of(b)));
            const Gp d = live_after(a) ? define() : define_from(a);
            a_.lea(d, ptr(from.r64(), sub ? -k : k));
            a_.movzx(d, d.r16());
            return;
        }
        const Gp d = define_from(a);
        alu(sub ? Alu::Sub : Alu::Add, d, a == b ? Ref(at_) : b, n.wide);
        ef_set(Ef::Arithmetic, Ref(at_));
    }
    // Whether something in the line itself, soon, takes a flag from this operation.
    bool flags_wanted(Ref n) const {
        for (size_t k = size_t(n) + 1; k < std::min(nodes_.size(), size_t(n) + 6); k++) {
            const Flag& f = nodes_[k].carry;
            if (f.a == n && f.kind != FlagKind::None && f.kind != FlagKind::Bit) {
                return true;
            }
        }
        return false;
    }

    void emit_logic(const Node& n) {
        Ref a = n.a;
        Ref b = n.b;
        if (is_const(a)) {
            std::swap(a, b);
        }
        Gp other;
        if (!is_const(b)) {
            other = use(b);
        }
        const Gp d = sized(define_from(a), n.wide);
        const auto go = [&](const auto& y) {
            if (n.op == IrOp::And) {
                a_.and_(d, y);
            } else if (n.op == IrOp::Or) {
                a_.or_(d, y);
            } else {
                a_.xor_(d, y);
            }
        };
        if (is_const(b)) {
            go(imm(n.wide ? int32_t(int16_t(uint16_t(const_of(b)))) : int32_t(int8_t(uint8_t(const_of(b))))));
        } else {
            go(sized(other, n.wide));
        }
        ef_set(Ef::Logic, Ref(at_));
    }

    void emit(const Node& n) {
        switch (n.op) {
            case IrOp::Const: case IrOp::Reg: case IrOp::Sp: return;  // made where they are used
            case IrOp::Add: case IrOp::Sub: emit_arithmetic(n); return;
            case IrOp::And: case IrOp::Or: case IrOp::Xor: emit_logic(n); return;
            case IrOp::Shr1: {
                const Gp d = define_from(n.a);
                a_.shr(d, imm(1));
                ef_set(Ef::ShiftedOut, Ref(at_), n.a);
                return;
            }
            case IrOp::Sar1: {
                const Gp d = define_from(n.a);
                a_.sar(d.r8(), imm(1));
                ef_set(Ef::ShiftedOut, Ref(at_), n.a);
                return;
            }
            case IrOp::Shl1: {
                const Gp d = define_from(n.a);
                a_.add(d.r16(), d.r16());
                ef_none();
                return;
            }
            case IrOp::Ror: {
                use(n.a);
                to_carry(n.carry);
                const Gp d = define_from(n.a);
                a_.rcr(d.r8(), imm(1));
                ef_none();
                return;
            }
            case IrOp::Swap: {
                const Gp d = define_from(n.a);
                a_.rol(d.r8(), imm(4));
                ef_none();
                return;
            }
            case IrOp::Pair: {
                if (is_const(n.b)) {
                    const Gp d = define_from(n.a);
                    if (const_of(n.b) != 0) {
                        a_.or_(d, imm(const_of(n.b) << 8));
                        ef_none();
                    }
                    return;
                }
                Gp low;
                if (!is_const(n.a)) {
                    low = use(n.a);
                }
                const Gp d = define_from(n.b);
                a_.shl(d, imm(8));
                if (is_const(n.a)) {
                    a_.or_(d, imm(const_of(n.a)));
                } else {
                    a_.or_(d, n.a == n.b ? original_low(d) : low);
                }
                ef_none();
                return;
            }
            case IrOp::Lo: {
                const Gp d = define_from(n.a);
                a_.movzx(d, d.r8());
                return;
            }
            case IrOp::Hi: {
                const Gp d = define_from(n.a);
                a_.shr(d, imm(8));
                ef_none();
                return;
            }
            case IrOp::Mul: {
                const bool a_signed = (n.imm & 1) != 0;
                const bool b_signed = (n.imm & 2) != 0;
                fetch(ecx, n.b);
                if (b_signed) {
                    a_.movsx(ecx, cl);
                }
                const Gp d = define_from(n.a);
                if (a_signed) {
                    a_.movsx(d, d.r8());
                }
                a_.imul(d, ecx);
                if (a_signed || b_signed) {
                    a_.movzx(d, d.r16());
                }
                ef_none();
                return;
            }
            case IrOp::Bld: {
                const Gp d = define_from(n.a);
                a_.movzx(eax, data(kSreg, 1));
                a_.shr(eax, imm(6));
                a_.and_(eax, imm(1));
                if (n.imm != 0) {
                    a_.shl(eax, imm(n.imm));
                }
                a_.and_(d, imm(0xFF & ~(1u << n.imm)));
                a_.or_(d, eax);
                ef_none();
                return;
            }
            case IrOp::SregValue: {
                store_flags(trace_.exits[n.exit].flags, true);
                if (needed_[at_]) {
                    a_.mov(define(), eax);
                }
                ef_none();
                return;
            }
            case IrOp::Load: {
                const Mem from = operand_address(n, n.wide ? 2 : 1);
                a_.movzx(define_dropping(n.a), from);
                return;
            }
            case IrOp::Lpm: {
                fetch(eax, n.a);
                a_.and_(eax, imm(kFlashWords * 2 - 1));
                a_.movzx(define(), Mem(kCore, rax, 0, kOffFlash, 1));
                ef_none();
                return;
            }
            case IrOp::ReadDevice: {
                call_device(n, kOffRead, kNoRef);
                if (live_after(Ref(at_)) || used_by_own_exit()) {
                    a_.movzx(define(), al);
                }
                a_.test(eax, imm(0x100));
                exit_if(CondCode::kNZ, n.exit);
                return;
            }
            case IrOp::Store: {
                const bool constant = is_const(n.b);
                Gp value;
                if (!constant) {
                    value = use(n.b);
                }
                const Mem to = operand_address(n, n.wide ? 2 : 1);
                if (constant) {
                    a_.mov(to, imm(n.wide ? int32_t(int16_t(uint16_t(const_of(n.b)))) : int32_t(int8_t(uint8_t(const_of(n.b))))));
                } else {
                    a_.mov(to, sized(value, n.wide));
                }
                return;
            }
            case IrOp::WriteDevice:
                call_device(n, kOffWrite, n.b);
                a_.test(eax, eax);
                exit_if(CondCode::kNZ, n.exit);
                return;
            case IrOp::WriteBit: write_bit(n); return;
            case IrOp::SetBits:
                a_.or_(data(n.imm, 1), imm(int32_t(int8_t(uint8_t(n.aux)))));
                ef_none();
                return;
            case IrOp::ClearBits:
                a_.and_(data(n.imm, 1), imm(int32_t(int8_t(uint8_t(~n.aux)))));
                ef_none();
                return;
            case IrOp::SregStore: {
                if (is_const(n.a)) {
                    a_.mov(data(kSreg, 1), imm(int32_t(int8_t(uint8_t(const_of(n.a))))));
                } else {
                    a_.mov(data(kSreg, 1), use(n.a).r8());
                }
                return;
            }
            case IrOp::SetT:
                fetch(eax, n.a);
                if (n.imm != 0) {
                    a_.shr(eax, imm(n.imm));
                }
                a_.and_(eax, imm(1));
                a_.shl(eax, imm(6));
                a_.movzx(ecx, data(kSreg, 1));
                a_.and_(ecx, imm(0xBF));
                a_.or_(ecx, eax);
                a_.mov(data(kSreg, 1), cl);
                ef_none();
                return;
            case IrOp::Wdr:
                guest_cycles(n.cycles);
                a_.mov(Mem(kCore, kOffWdr, 8), rax);
                return;
            case IrOp::Check:
                // unsigned: below the SRAM wraps to far above it
                a_.lea(ecx, ptr(use(n.a).r64(), n.imm - int32_t(kSramBase)));
                a_.cmp(ecx, imm(core_.sram_size - n.aux));
                ef_none();
                exit_if(CondCode::kA, n.exit);
                return;
            case IrOp::CheckGate:
                a_.movzx(eax, data(n.imm, 1));
                if (is_const(n.b)) {
                    a_.xor_(eax, imm(const_of(n.b)));
                } else {
                    a_.xor_(eax, use(n.b));
                }
                a_.test(Mem(kCore, kOffGate + n.imm, 1), al);
                ef_none();
                exit_if(CondCode::kNE, n.exit);
                return;
            case IrOp::CheckIrq:
                a_.cmp(Mem(kCore, kOffLines, 4), imm(0));
                ef_none();
                exit_if(CondCode::kNE, n.exit);
                return;
            case IrOp::Guard: {
                if (n.carry.kind == FlagKind::Const) {
                    if ((n.carry.bit != 0) != n.expect) {
                        const asmjit::Label out = a_.new_label();
                        a_.jmp(out);
                        off_line(out, trace_.exits[n.exit]);
                    }
                    return;
                }
                const CondCode cond = condition(n.carry);
                exit_if(n.expect ? negate(cond) : cond, n.exit);
                return;
            }
            case IrOp::GuardWord: {
                const Mem word = operand_address(n, 2);
                a_.cmp(word, imm(int32_t(int16_t(uint16_t(n.aux)))));
                ef_none();
                exit_if(CondCode::kNE, n.exit);
                return;
            }
            case IrOp::End: emit_exit(trace_.exits[n.exit]); return;
            case IrOp::EndDynamic: {
                const Exit& e = trace_.exits[n.exit];
                store_guest(e);
                // (store_guest only reads the registers of the pool)
                fetch(eax, n.a);
                a_.and_(eax, imm(kPcMask));
                refund(e);
                a_.jmp(Mem(kCore, rax, 3, kOffEntry + int32_t(tier_) * int32_t(sizeof(Core::Jit::entry[0])), 8));
                return;
            }
        }
    }
    bool used_by_own_exit() const {
        return !uses_[at_].empty();
    }
    // Pair of a value with itself: after the shift the low byte is gone from d, and may have been nowhere else
    Gp original_low(const Gp& d) {
        a_.mov(eax, d);
        a_.shr(eax, imm(8));
        return eax;
    }
    // A result that may take the register of `from`, whose last use is inside the same instruction
    Gp define_dropping(Ref from) {
        if (from != kNoRef && where_[from].reg >= 0 && !live_after(from)) {
            const auto p = size_t(where_[from].reg);
            unbind(p);
            bind(Ref(at_), p);
            return kPool[p];
        }
        return define();
    }

    struct PendingLink {
        std::unique_ptr<Link> link;
        asmjit::Label after_jump;
    };

    const Stubs& stubs_;
    const Core& core_;
    const Trace& trace_;
    const std::vector<Node>& nodes_;
    const Tier tier_;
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

    template <size_t N>
    static std::array<Ref, N> none() {
        std::array<Ref, N> out{};
        out.fill(kNoRef);
        return out;
    }

    Ef ef_ = Ef::None;
    Ref ef_of_ = kNoRef;
    Ref ef_from_ = kNoRef;
};

}  // namespace

Stubs emit_stubs(sim::jit::CodeMemory& memory) {
    Thrower thrower;
    asmjit::CodeHolder code;
    code.init(asmjit::Environment::host());
    code.set_error_handler(&thrower);
    Assembler a(&code);
    const Gp saved[6] = {rbx, rbp, r12, r13, r14, r15};

    // void enter(Core* rdi, int64_t budget rsi, void* where rdx)
    for (const Gp& r : saved) {
        a.push(r);
    }
    a.sub(rsp, imm(kFrame));
    a.mov(kCore, rdi);
    a.mov(kBudget, esi);
    a.jmp(rdx);

    // no trace at the word address in eax
    const asmjit::Label no_trace = a.new_label();
    a.bind(no_trace);
    a.mov(Mem(kCore, kOffPc, 4), eax);

    const asmjit::Label leave = a.new_label();
    a.bind(leave);
    // the budget may be a little below 0: a branch that cost more than the way the trace was charged for
    a.movsxd(rax, kBudget);
    a.mov(rcx, Mem(kCore, kOffEntryLimit, 8));
    a.sub(rcx, rax);
    a.mov(Mem(kCore, kOffCycles, 8), rcx);
    a.add(rsp, imm(kFrame));
    for (size_t k = 6; k-- > 0;) {
        a.pop(saved[k]);
    }
    a.ret();

    std::byte* const base = install(memory, code);
    if (base == nullptr) {
        throw sim::jit::JitError("avr jit: no room for the entry code");
    }
    Stubs out;
    std::memcpy(&out.enter, &base, sizeof(base));
    out.leave = base + code.label_offset_from_base(leave);
    out.no_trace = base + code.label_offset_from_base(no_trace);
    return out;
}

std::unique_ptr<Compiled> emit_trace(sim::jit::CodeMemory& memory, const Stubs& stubs, const Core& core,
                                     const Trace& trace, Tier tier) {
    return Emitter(stubs, core, trace, tier).run(memory);
}

}  // namespace sim::avr::jit

#else

#include "common/jit/jit_error.h"

namespace sim::avr::jit {

// No backend for this host: the machine never asks for a trace (kHostHasJit).
Stubs emit_stubs(sim::jit::CodeMemory&) {
    throw sim::jit::JitError("avr jit: no backend for this host");
}
std::unique_ptr<Compiled> emit_trace(sim::jit::CodeMemory&, const Stubs&, const Core&, const Trace&, Tier) {
    return nullptr;
}

}  // namespace sim::avr::jit

#endif
