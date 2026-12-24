// x86-64, System V ABI. Registers while native code runs:
//
//   rbx             Core
//   ebp             the budget: cycles left before the limit, less what the running trace is charged for already
//   eax, ecx, edx   temporaries
//   the ten others  values of the trace (kPool), 8, 16 or 32 bits, zero-extended
//
// The trace is one line, so allocation is one forward pass: every use is known, and when a register is needed the value
// whose next use is farthest away goes to its stack slot (or nowhere, if it can be had again: a constant, a guest word
// as it was on entry).
//
// The host's flags are tracked as if they were a register: `ef_` says which operation they came from, so a branch right
// after a compare is one jump, and an exit right after one needs no second compare.
#include "jit/emit.h"

#if defined(__x86_64__)

#include <asmjit/core.h>
#include <asmjit/x86.h>

#include <algorithm>
#include <cstring>

#include "common/jit/jit_error.h"

namespace sim::c166::jit {

namespace {

using namespace asmjit::x86;
using asmjit::imm;

const Gp kCore = rbx;
const Gp kBudget = ebp;
constexpr size_t kPoolSize = 10;
const Gp kPool[kPoolSize] = {esi, edi, r8d, r9d, r10d, r11d, r12d, r13d, r14d, r15d};
constexpr size_t kFirstCalleeSaved = 6;  // r12d..r15d survive a helper call

constexpr int32_t kSpillSlots = 200;
constexpr int32_t kMoveSlots = 32;
// entry pushes six registers after the return address: 8 mod 16 more makes calls aligned
constexpr int32_t kFrame = (kSpillSlots + kMoveSlots) * 4 + 8;

constexpr auto kOffState = int32_t(offsetof(Core, s));
constexpr auto kOffCycles = kOffState + int32_t(offsetof(CpuState, cycles));
constexpr auto kOffPc = kOffState + int32_t(offsetof(CpuState, pc));
constexpr auto kOffPsw = kOffState + int32_t(offsetof(CpuState, psw));
constexpr auto kOffExtLeft = kOffState + int32_t(offsetof(CpuState, ext_left));
constexpr auto kOffExtRegs = kOffState + int32_t(offsetof(CpuState, ext_regs));
constexpr auto kOffExt = kOffState + int32_t(offsetof(CpuState, ext));
constexpr auto kOffExtValue = kOffState + int32_t(offsetof(CpuState, ext_value));
constexpr auto kOffJit = int32_t(offsetof(Core, jit));
constexpr auto kOffEntryLimit = kOffJit + int32_t(offsetof(Core::Jit, entry_limit));
constexpr auto kOffLink = kOffJit + int32_t(offsetof(Core::Jit, link));
constexpr auto kOffBailed = kOffJit + int32_t(offsetof(Core::Jit, bailed));
constexpr auto kOffRead = kOffJit + int32_t(offsetof(Core::Jit, read));
constexpr auto kOffWrite = kOffJit + int32_t(offsetof(Core::Jit, write));
constexpr auto kOffLoad = kOffJit + int32_t(offsetof(Core::Jit, load));
constexpr auto kOffStore = kOffJit + int32_t(offsetof(Core::Jit, store));
constexpr auto kOffFlags = kOffJit + int32_t(offsetof(Core::Jit, flags));

constexpr int32_t kPageMask = (1 << kPageShift) - 1;

// Where the guest word `k` (jit/trace.h) is kept.
constexpr int32_t home(size_t k) {
    switch (k) {
        case kWordSp: return kOffState + int32_t(offsetof(CpuState, sp));
        case kWordMdl: return kOffState + int32_t(offsetof(CpuState, mdl));
        case kWordMdh: return kOffState + int32_t(offsetof(CpuState, mdh));
        case kWordMdc: return kOffState + int32_t(offsetof(CpuState, mdc));
        default: return kOffState + int32_t(2 * k);
    }
}
static_assert(offsetof(CpuState, r) == 0 && home(kWordMdh) == home(kWordMdl) + 2);

void check(asmjit::Error error, const char* what) {
    if (error != asmjit::Error::kOk) {
        throw sim::jit::JitError(std::string("c166 jit: ") + what + " failed");
    }
}

// An assembler's mistakes (an operand no instruction takes) as exceptions, at the instruction.
class Thrower final : public asmjit::ErrorHandler {
   public:
    void handle_error(asmjit::Error, const char* message, asmjit::BaseEmitter*) override {
        throw sim::jit::JitError(std::string("c166 jit: ") + message);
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
    Emitter(const Stubs& stubs, const Context& context, const Trace& trace, Tier tier, void* const* entries)
        : stubs_(stubs), context_(context), trace_(trace), nodes_(trace.nodes), tier_(tier), entries_(entries) {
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
            case IrOp::Store: case IrOp::StoreNear: case IrOp::StoreFar: case IrOp::WriteDevice: case IrOp::CheckStack:
            case IrOp::Guard: case IrOp::GuardSame: case IrOp::GuardMemory: case IrOp::End: case IrOp::EndDynamic:
            case IrOp::ReadDevice:  // reading a device can change it
            case IrOp::LoadNear: case IrOp::LoadFar:  // these may find one, or an odd address
            case IrOp::Divide:      // overflow is the interpreter's
            case IrOp::PswValue:    // and this one stores PSW
                return true;
            case IrOp::Const: case IrOp::Word: case IrOp::Add: case IrOp::Sub: case IrOp::And: case IrOp::Or:
            case IrOp::Xor: case IrOp::Shl: case IrOp::Shr: case IrOp::Sar: case IrOp::Rol: case IrOp::Ror:
            case IrOp::WideShl: case IrOp::WideShr: case IrOp::WideSar:
            case IrOp::Byte0: case IrOp::Byte1: case IrOp::SignExtend: case IrOp::WithByte0: case IrOp::WithByte1:
            case IrOp::Pair: case IrOp::Half0: case IrOp::Half1: case IrOp::Mul: case IrOp::Leading: case IrOp::Bit:
            case IrOp::WithBit: case IrOp::FlagValue: case IrOp::Load:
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
    // as an instruction's immediate, sign-extended from its own size
    asmjit::Imm const_imm(Ref r, uint8_t size) const {
        const uint32_t v = const_of(r);
        return imm(size == 1 ? int32_t(int8_t(uint8_t(v))) : size == 2 ? int32_t(int16_t(uint16_t(v))) : int32_t(v));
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
    bool bare_compare(Ref v) const {
        const Node& n = nodes_[v];
        return n.op == IrOp::Sub && n.compare && !needed_[v] && n.carry.kind == FlagKind::None;
    }
    template <class Fn>
    void flag_leaves(const Flag& f, Fn&& fn) const {
        switch (f.kind) {
            case FlagKind::None: case FlagKind::Memory: case FlagKind::Const: return;
            case FlagKind::Bit: case FlagKind::Least: case FlagKind::Any: case FlagKind::Wide: fn(f.a); return;
            case FlagKind::Zero: case FlagKind::Sign:
                if (bare_compare(f.a)) {
                    arithmetic_leaves(f.a, fn);
                } else {
                    fn(f.a);
                }
                return;
            case FlagKind::Carry: case FlagKind::Overflow: case FlagKind::Compare: arithmetic_leaves(f.a, fn); return;
        }
    }
    // The value an exit takes a word from: half of a product nobody else wanted halved is taken from the whole.
    Ref exit_source(Ref v) const {
        const Node& n = nodes_[v];
        return (n.op == IrOp::Half0 || n.op == IrOp::Half1) && !needed_[v] ? n.a : v;
    }
    template <class Fn>
    void exit_leaves(const Node& n, Fn&& fn) const {
        const Exit& e = trace_.exits[n.exit];
        for (const Flag& f : e.flags) {
            flag_leaves(f, fn);
        }
        if (n.op == IrOp::PswValue) {
            return;  // the flags are all it stores
        }
        for (const Ref r : e.words) {
            if (r != kNoRef) {
                fn(exit_source(r));
            }
        }
        if (e.ext_value != kNoRef) {
            fn(e.ext_value);
        }
    }
    template <class Fn>
    void operands(const Node& n, Fn&& fn) const {
        for (const Ref r : {n.a, n.b, n.c}) {
            if (r != kNoRef) {
                fn(r);
            }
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
            const auto count = std::ranges::count(needed_, true);
            for (const Node& n : nodes_) {
                if (is_effect(n.op)) {
                    operands(n, [this](Ref o) { mark(o); });
                    if (n.exit != 0xFFFF) {
                        exit_leaves(n, [this](Ref o) { mark(o); });
                    }
                }
            }
            for (size_t k = 0; k < nodes_.size(); k++) {  // a value's own flag operands may have changed likewise
                if (needed_[k]) {
                    operands(nodes_[k], [this](Ref o) { mark(o); });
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
                exit_leaves(n, use(n.op == IrOp::PswValue || n.op == IrOp::End || n.op == IrOp::EndDynamic));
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
        return op == IrOp::Const || op == IrOp::Word || where_[r].slot >= 0;
    }
    static Mem slot(int32_t k, uint32_t size = 4) {
        return Mem(rsp, k * 4, size);
    }
    static Mem move_slot(int32_t k) {
        return slot(kSpillSlots + k);
    }
    static Mem core(int32_t offset, uint32_t size) {
        return Mem(kCore, offset, size);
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
            throw sim::jit::JitError("c166 jit: out of spill slots");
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
            throw sim::jit::JitError("c166 jit: every register is pinned");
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
        } else if (n.op == IrOp::Word) {
            a_.movzx(to, core(home(size_t(n.imm)), 2));
        } else {
            throw sim::jit::JitError("c166 jit: a value is nowhere");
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
        for (Ref& r : slot_owner_) {
            if (r != kNoRef && !live_after(r)) {
                where_[r].slot = -1;
                r = kNoRef;
            }
        }
    }
    static Gp sized(const Gp& r, uint8_t size) {
        return size == 1 ? r.r8() : size == 2 ? r.r16() : r.r32();
    }

    // ---------------------------------------------------------------------------------- flags
    enum class Ef : uint8_t {
        None,
        Arithmetic,  // of the Add or Sub ef_of_
        Value,       // ZF and SF of the value ef_of_
    };
    void ef_none() {
        ef_ = Ef::None;
    }
    void ef_set(Ef kind, Ref of) {
        ef_ = kind;
        ef_of_ = of;
    }
    bool ef_is(Ef kind, Ref of) const {
        return ef_ == kind && ef_of_ == of;
    }

    // op `x`, r with r anywhere: a register, a constant or memory
    enum class Alu : uint8_t { Add, Sub, Cmp, Adc, Sbb };
    void alu(Alu op, const Gp& x, Ref r, uint8_t size) {
        const auto go = [&](const auto& y) {
            const Gp d = sized(x, size);
            switch (op) {
                case Alu::Add: a_.add(d, y); return;
                case Alu::Sub: a_.sub(d, y); return;
                case Alu::Cmp: a_.cmp(d, y); return;
                case Alu::Adc: a_.adc(d, y); return;
                case Alu::Sbb: a_.sbb(d, y); return;
            }
        };
        if (is_const(r)) {
            go(const_imm(r, size));
        } else if (where_[r].reg >= 0) {
            go(sized(kPool[where_[r].reg], size));
        } else if (where_[r].slot >= 0) {
            go(slot(where_[r].slot, size));
        } else if (nodes_[r].op == IrOp::Word) {
            go(core(home(size_t(nodes_[r].imm)), size));
        } else {
            throw sim::jit::JitError("c166 jit: an operand is nowhere");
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
            alu(Alu::Sub, eax, sub ? x.b : x.a, x.size);
            alu(Alu::Sub, eax, sub ? n : x.b, x.size);
            fetch(ecx, x.a);
            a_.bt(eax, imm(0));
            alu(sub ? Alu::Sbb : Alu::Adc, ecx, x.b, x.size);
        } else if (from_operands(n)) {
            if (sub && where_[x.a].reg >= 0) {
                alu(Alu::Cmp, kPool[where_[x.a].reg], x.b, x.size);
            } else {
                fetch(eax, x.a);
                alu(sub ? Alu::Cmp : Alu::Add, eax, x.b, x.size);
            }
        } else {
            fetch(eax, n);
            alu(sub ? Alu::Add : Alu::Sub, eax, x.b, x.size);
            alu(sub ? Alu::Cmp : Alu::Add, eax, x.b, x.size);
        }
        ef_set(Ef::Arithmetic, n);
    }
    // Zero and Sign, of a value or of a compare that has none
    void zero_and_sign(Ref v) {
        if (ef_is(Ef::Arithmetic, v) || ef_is(Ef::Value, v)) {
            return;
        }
        if (bare_compare(v)) {
            flags_of(v);
            return;
        }
        const Gp r = sized(in_register(v, eax), nodes_[v].size);
        a_.test(r, r);
        ef_set(Ef::Value, v);
    }

    // Leaves the flag in the host's flags; returns the condition that holds when it is 1. Uses eax and ecx.
    CondCode condition(const Flag& f) {
        const CondCode cond = plain_condition(f);
        return f.invert ? negate(cond) : cond;
    }
    CondCode plain_condition(const Flag& f) {
        switch (f.kind) {
            case FlagKind::Memory:
                a_.test(core(kOffPsw, 1), imm(int32_t(int8_t(uint8_t(1u << f.bit)))));
                ef_none();
                return CondCode::kNZ;
            case FlagKind::Bit: {
                const Gp r = in_register(f.a, eax);
                if (f.bit < 8) {
                    a_.test(r.r8(), imm(int32_t(int8_t(uint8_t(1u << f.bit)))));
                } else {
                    a_.test(r, imm(int32_t(1u << f.bit)));
                }
                ef_none();
                return CondCode::kNZ;
            }
            case FlagKind::Any:
                a_.test(in_register(f.a, eax), imm(int32_t(f.mask)));
                ef_none();
                return CondCode::kNZ;
            case FlagKind::Zero: zero_and_sign(f.a); return CondCode::kZ;
            case FlagKind::Sign: zero_and_sign(f.a); return CondCode::kS;
            case FlagKind::Least:
                a_.cmp(in_register(f.a, eax), imm(nodes_[f.a].size == 1 ? 0x80 : 0x8000));
                ef_none();
                return CondCode::kZ;
            case FlagKind::Wide:
                fetch(eax, f.a);
                a_.movsx(ecx, ax);
                a_.cmp(ecx, eax);
                ef_none();
                return CondCode::kNZ;
            case FlagKind::Carry: flags_of(f.a); return CondCode::kB;
            case FlagKind::Overflow: flags_of(f.a); return CondCode::kO;
            case FlagKind::Compare:
                flags_of(f.a);
                return f.bit == cc::kSlt ? CondCode::kL : f.bit == cc::kSle ? CondCode::kLE : CondCode::kBE;
            case FlagKind::Const:
                a_.mov(eax, imm(f.bit));
                a_.test(eax, eax);
                ef_none();
                return CondCode::kNZ;
            case FlagKind::None: break;
        }
        throw sim::jit::JitError("c166 jit: not a flag");
    }
    // The flag as the host's carry.
    void to_carry(const Flag& f) {
        switch (f.kind) {
            case FlagKind::Const:
                if (f.bit) {
                    a_.stc();
                } else {
                    a_.clc();
                }
                break;
            case FlagKind::Memory: a_.bt(core(kOffPsw, 2), imm(f.bit)); break;
            case FlagKind::Bit: a_.bt(in_register(f.a, eax), imm(f.bit)); break;
            case FlagKind::Carry: flags_of(f.a); break;
            case FlagKind::Zero: case FlagKind::Sign: case FlagKind::Least: case FlagKind::Any: case FlagKind::Wide:
            case FlagKind::Overflow: case FlagKind::Compare: {
                Flag plain_flag = f;
                plain_flag.invert = false;
                a_.set(condition(plain_flag), al);
                a_.add(al, imm(-1));
                break;
            }
            case FlagKind::None: throw sim::jit::JitError("c166 jit: not a carry");
        }
        if (f.invert) {
            a_.cmc();
        }
        ef_none();
    }

    // PSW in memory brought up to date with these flags; its value is left in eax if `value`. Uses ecx and edx too.
    void store_flags(const std::array<Flag, kFlags>& flags, bool value) {
        uint32_t left = 0;
        uint32_t constants = 0;
        for (unsigned f = 0; f < kFlags; f++) {
            if (flags[f].kind == FlagKind::Memory && flags[f].bit == f && !flags[f].invert) {
                continue;
            }
            left |= 1u << f;
        }
        const uint32_t changed = left;
        for (unsigned f = 0; f < kFlags; f++) {
            if ((left >> f & 1) != 0 && flags[f].kind == FlagKind::Const) {
                left &= ~(1u << f);
                constants |= flags[f].bit ? 1u << f : 0u;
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
            ef_none();
        };
        const auto from_host = [&](uint32_t mask) {
            a_.lahf();
            a_.set(CondCode::kO, al);
            a_.rol(ax, imm(8));
            a_.movzx(eax, ax);
            a_.movzx(eax, Mem(kCore, rax, 0, kOffFlags, 1));
            if (mask != 0x0F) {
                a_.and_(eax, imm(mask));
            }
            collect();
            left &= ~mask;
        };
        const auto takes = [&](unsigned f, FlagKind kind, Ref v) {
            return (left >> f & 1) != 0 && flags[f].kind == kind && flags[f].a == v && !flags[f].invert;
        };
        const auto value_mask = [&](Ref v) {
            return (takes(kFlagN, FlagKind::Sign, v) ? 1u << kFlagN : 0u) | (takes(kFlagZ, FlagKind::Zero, v) ? 1u << kFlagZ : 0u);
        };
        const auto arithmetic_mask = [&](Ref v) {
            return value_mask(v) | (takes(kFlagC, FlagKind::Carry, v) ? 1u << kFlagC : 0u) |
                   (takes(kFlagV, FlagKind::Overflow, v) ? 1u << kFlagV : 0u);
        };
        // what the host's flags hold right now first
        if (ef_ == Ef::Arithmetic && arithmetic_mask(ef_of_) != 0) {
            from_host(arithmetic_mask(ef_of_));
        } else if (ef_ == Ef::Value && value_mask(ef_of_) != 0) {
            from_host(value_mask(ef_of_));
        }
        for (const unsigned f : {kFlagC, kFlagV}) {
            if ((left >> f & 1) != 0 && !flags[f].invert &&
                (flags[f].kind == FlagKind::Carry || flags[f].kind == FlagKind::Overflow)) {
                const uint32_t mask = arithmetic_mask(flags[f].a);
                if (mask != 0) {
                    flags_of(flags[f].a);
                    from_host(mask);
                }
            }
        }
        for (const unsigned f : {kFlagN, kFlagZ}) {
            if ((left >> f & 1) != 0 && value_mask(flags[f].a) != 0 &&
                (flags[f].kind == FlagKind::Sign || flags[f].kind == FlagKind::Zero)) {
                const uint32_t mask = value_mask(flags[f].a);
                zero_and_sign(flags[f].a);
                from_host(mask);
            }
        }
        for (unsigned f = 0; f < kFlags; f++) {
            if ((left >> f & 1) == 0) {
                continue;
            }
            const CondCode cond = condition(flags[f]);
            a_.set(cond, al);
            a_.movzx(eax, al);
            if (f != 0) {
                a_.shl(eax, imm(f));
            }
            collect();
        }
        ef_none();
        if (changed == 0) {
            if (value) {
                a_.movzx(eax, core(kOffPsw, 2));
            }
            return;
        }
        a_.movzx(eax, core(kOffPsw, 2));
        a_.and_(eax, imm(int32_t(0xFFFF & ~changed)));
        if (started) {
            a_.or_(eax, edx);
        }
        if (constants != 0) {
            a_.or_(eax, imm(constants));
        }
        a_.mov(core(kOffPsw, 2), ax);
    }

    // ---------------------------------------------------------------------------------- ways out
    void store_guest(const Exit& e) {
        store_flags(e.flags, false);

        // A word that takes over another's entry value reads it from memory; fetch those first whose home is about to
        // be overwritten.
        std::array<bool, kWords> moved{};
        const auto from_memory = [&](Ref r) {
            return r != kNoRef && nodes_[r].op == IrOp::Word && where_[r].reg < 0 && where_[r].slot < 0;
        };
        const auto save = [&](Ref r, size_t k) {
            a_.movzx(eax, core(home(size_t(nodes_[r].imm)), 2));
            a_.mov(move_slot(int32_t(k)), eax);
        };
        for (size_t k = 0; k < kWords; k++) {
            if (from_memory(e.words[k]) && e.words[size_t(nodes_[e.words[k]].imm)] != kNoRef) {
                save(e.words[k], k);
                moved[k] = true;
            }
        }
        const bool save_ext = from_memory(e.ext_value) && e.words[size_t(nodes_[e.ext_value].imm)] != kNoRef;
        if (save_ext) {
            save(e.ext_value, kWords);
        }
        for (size_t k = 0; k < kWords; k++) {
            const Ref v = e.words[k];
            if (v == kNoRef) {
                continue;
            }
            const Node& n = nodes_[v];
            const Ref above = k + 1 < kWords && home(k + 1) == home(k) + 2 ? e.words[k + 1] : kNoRef;
            if (n.op == IrOp::Const) {
                if (above != kNoRef && is_const(above)) {
                    a_.mov(core(home(k), 4), imm(int32_t(const_of(v) | (const_of(above) << 16))));
                    k++;
                } else {
                    a_.mov(core(home(k), 2), const_imm(v, 2));
                }
                continue;
            }
            if (moved[k]) {
                a_.mov(eax, move_slot(int32_t(k)));
                a_.mov(core(home(k), 2), ax);
                continue;
            }
            const Ref source = exit_source(v);
            if (source != v && n.op == IrOp::Half0 && above != kNoRef && nodes_[above].op == IrOp::Half1 &&
                exit_source(above) == source) {
                a_.mov(core(home(k), 4), in_register(source, eax));
                k++;
                continue;
            }
            if (source != v && n.op == IrOp::Half1) {
                fetch(eax, source);
                a_.shr(eax, imm(16));
                a_.mov(core(home(k), 2), ax);
                continue;
            }
            a_.mov(core(home(k), 2), in_register(source, eax).r16());
        }
        if (e.ext.left != 0) {
            a_.mov(core(kOffExtLeft, 1), imm(e.ext.left));
            a_.mov(core(kOffExtRegs, 1), imm(e.ext.regs ? 1 : 0));
            a_.mov(core(kOffExt, 1), imm(int32_t(e.ext.kind)));
            if (e.ext.known) {
                a_.mov(core(kOffExtValue, 2), imm(int32_t(int16_t(e.ext.value))));
            } else {
                if (save_ext) {
                    a_.mov(eax, move_slot(int32_t(kWords)));
                } else {
                    fetch(eax, e.ext_value);
                }
                a_.mov(core(kOffExtValue, 2), ax);
            }
        }
    }
    void refund(const Exit& e) {
        const int32_t back = int32_t(trace_.cycles) - int32_t(e.cycles);
        if (back != 0) {
            a_.add(kBudget, imm(back));
        }
    }
    void leave_to_engine(uint32_t pc) {
        a_.mov(core(kOffPc, 4), imm(pc));
        a_.jmp(imm(uint64_t(reinterpret_cast<uintptr_t>(stubs_.leave))));
    }
    void emit_link(uint32_t target) {
        auto link = std::make_unique<Link>();
        link->target = target;
        link->tier = tier_;
        // jmp rel32, to the next instruction until it is patched. Written as bytes: the assembler would shorten it.
        static constexpr uint8_t kJump[5] = {0xE9, 0, 0, 0, 0};
        check(a_.embed(kJump, sizeof(kJump)), "embed");
        const asmjit::Label after = a_.new_label();
        a_.bind(after);
        a_.mov(rax, imm(uint64_t(reinterpret_cast<uintptr_t>(link.get()))));
        a_.mov(core(kOffLink, 8), rax);
        leave_to_engine(target);
        links_.push_back({std::move(link), after});
    }
    void emit_exit(const Exit& e) {
        store_guest(e);
        refund(e);
        switch (e.kind) {
            case ExitKind::Link: emit_link(e.pc); return;
            case ExitKind::Bail:
                a_.mov(core(kOffBailed, 1), imm(1));
                leave_to_engine(e.pc);
                return;
            case ExitKind::Event: leave_to_engine(e.pc); return;
            case ExitKind::Dynamic: break;
        }
        throw sim::jit::JitError("c166 jit: a dynamic exit off the line");
    }
    template <class Fn>
    void off_line(Fn&& fn) {
        const Ef ef = ef_;
        const Ref ef_of = ef_of_;
        check(a_.section(cold_), "section");
        fn();
        check(a_.section(code_.text_section()), "section");
        ef_set(ef, ef_of);
    }
    // Jumps to the exit's code, out of line, if `cond` holds.
    void exit_if(CondCode cond, uint16_t exit) {
        const asmjit::Label out = a_.new_label();
        a_.j(cond, out);
        off_line([&] {
            a_.bind(out);
            emit_exit(trace_.exits[exit]);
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
    // A device access: everything that must survive the call is put out of its reach.
    void call_device(const Node& n, int32_t helper) {
        for (size_t p = 0; p < kFirstCalleeSaved; p++) {
            if (owner_[p] != kNoRef && uses_[owner_[p]].back().at >= at_) {
                spill(owner_[p]);
            }
        }
        a_.lea(ecx, ptr(rbp, int32_t(trace_.cycles - n.cycles)));
        a_.mov(rax, core(kOffEntryLimit, 8));
        a_.sub(rax, rcx);
        a_.mov(core(kOffCycles, 8), rax);
        if (n.c != kNoRef) {
            fetch(edx, n.c);
            a_.mov(ecx, imm(n.size));
        }
        for (size_t p = 0; p < kFirstCalleeSaved; p++) {
            if (owner_[p] != kNoRef) {
                unbind(p);
            }
        }
        a_.mov(esi, imm(n.imm));
        a_.mov(rdi, kCore);
        a_.call(core(helper, 8));
        ef_none();
    }

    // The way of an access through a pointer that found no page, or was odd: the helper does it, or the interpreter.
    // Off the line, with every register put back, so that the line need not give any up. ecx: the address.
    void slow_access(const Node& n, const asmjit::Label& slow, const asmjit::Label& done, const Gp* result) {
        off_line([&] {
            a_.bind(slow);
            ef_none();
            const auto in_use = [this](size_t p) {
                return owner_[p] != kNoRef && owner_[p] != Ref(at_) && uses_[owner_[p]].back().at >= at_;
            };
            for (size_t p = 0; p < kFirstCalleeSaved; p++) {
                if (in_use(p)) {
                    a_.mov(move_slot(int32_t(p)), kPool[p]);
                }
            }
            if (n.op == IrOp::LoadNear || n.op == IrOp::StoreNear) {
                a_.or_(ecx, imm(int32_t(kNearAddress)));
            }
            if (result == nullptr) {
                fetch(edx, n.c);
                a_.mov(esi, ecx);
                a_.mov(ecx, imm(n.size));
            } else {
                a_.mov(esi, ecx);
                a_.mov(edx, imm(n.size));
            }
            a_.mov(rdi, kCore);
            a_.call(core(result == nullptr ? kOffStore : kOffLoad, 8));
            for (size_t p = 0; p < kFirstCalleeSaved; p++) {
                if (in_use(p)) {
                    a_.mov(kPool[p], move_slot(int32_t(p)));
                }
            }
            const asmjit::Label out = a_.new_label();
            a_.test(eax, imm(int32_t(kRefused)));
            a_.jnz(out);
            if (result != nullptr) {
                a_.mov(*result, eax);
            }
            a_.jmp(done);
            a_.bind(out);
            emit_exit(trace_.exits[n.exit]);
        });
        ef_none();
    }

    // The address a + imm (16 bits) in a register: ecx, or the pointer's own.
    Gp near_address(const Node& n) {
        if (is_const(n.a)) {
            a_.mov(ecx, imm((const_of(n.a) + uint32_t(n.imm)) & 0xFFFF));
            return ecx;
        }
        const Gp pointer = use(n.a);
        if (n.imm == 0) {
            return pointer;
        }
        a_.lea(ecx, ptr(pointer.r64(), n.imm));
        a_.movzx(ecx, cx);
        return ecx;
    }
    // The host address of an access through a pointer; jumps to `slow`, with the guest's in ecx, if there is none.
    Mem host_address(const Node& n, bool write, const asmjit::Label& slow) {
        const bool far = n.op == IrOp::LoadFar || n.op == IrOp::StoreFar;
        Gp address = near_address(n);
        if (far) {
            const bool page = n.aux == uint32_t(ExtKind::Page);
            const uint32_t mask = page ? 0x3FF : 0xFF;
            const int shift = page ? 14 : 16;
            if (address.id() != ecx.id()) {
                a_.mov(ecx, address);
            }
            if (page) {
                a_.and_(ecx, imm(0x3FFF));
            }
            if (is_const(n.b)) {
                a_.or_(ecx, imm(int32_t((const_of(n.b) & mask) << shift)));
            } else {
                fetch(eax, n.b);
                a_.and_(eax, imm(mask));
                a_.shl(eax, imm(shift));
                a_.or_(ecx, eax);
            }
            address = ecx;
        }
        const asmjit::Label none = address.id() == ecx.id() ? slow : a_.new_label();
        if (address.id() != ecx.id()) {
            off_line([&] {
                a_.bind(none);
                a_.mov(ecx, address);
                a_.jmp(slow);
            });
        }
        if (n.size == 2) {
            a_.test(address.r8(), imm(1));
            a_.jnz(none);
        }
        a_.mov(eax, address);
        a_.shr(eax, imm(kPageShift));
        const auto table = int32_t(far ? (write ? offsetof(Core, page_write) : offsetof(Core, page_read))
                                       : (write ? offsetof(Core, near_write) : offsetof(Core, near_read)));
        a_.mov(rax, Mem(kCore, rax, 3, table, 8));
        a_.test(rax, rax);
        a_.jz(none);
        ef_none();
        if (!far) {
            return Mem(rax, address.r64(), 0, 0, n.size);
        }
        a_.mov(edx, ecx);
        a_.and_(edx, imm(kPageMask));
        return Mem(rax, rdx, 0, 0, n.size);
    }
    void load_through(const Node& n) {
        const asmjit::Label slow = a_.new_label();
        const asmjit::Label done = a_.new_label();
        if (!is_const(n.a)) {
            use(n.a);
        }
        const Gp d = define();  // (made first: what it pushes out must be stored on both ways)
        const Mem from = host_address(n, false, slow);
        a_.movzx(d, from);
        a_.bind(done);
        slow_access(n, slow, done, &d);
    }
    void store_through(const Node& n) {
        const asmjit::Label slow = a_.new_label();
        const asmjit::Label done = a_.new_label();
        if (!is_const(n.a)) {
            use(n.a);
        }
        Gp value;
        if (!is_const(n.c)) {
            value = use(n.c);
        }
        const Mem to = host_address(n, true, slow);
        if (is_const(n.c)) {
            a_.mov(to, const_imm(n.c, n.size));
        } else {
            a_.mov(to, sized(value, n.size));
        }
        a_.bind(done);
        slow_access(n, slow, done, nullptr);
    }

    // ---------------------------------------------------------------------------------- operations
    Mem fixed_address(const Node& n) {
        if (n.a == kNoRef) {
            return core(n.imm, n.size);
        }
        return Mem(kCore, use(n.a).r64(), 0, n.imm, n.size);
    }

    void emit_arithmetic(const Node& n) {
        const bool sub = n.op == IrOp::Sub;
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
        if (n.carry.kind != FlagKind::None) {
            use(a);
            to_carry(n.carry);
            const Gp d = define_from(a);
            alu(sub ? Alu::Sbb : Alu::Adc, d, a == b ? Ref(at_) : b, n.size);
            ef_set(Ef::Arithmetic, Ref(at_));
            return;
        }
        // An address calculation, whose flags nobody asks for and whose constant would need a 16-bit immediate (slow to
        // decode): LEA leaves the host's flags alone, too.
        if (n.size == 2 && is_const(b) && !flags_wanted(Ref(at_)) && where_[a].reg >= 0) {
            const Gp from = use(a);
            const int32_t k = int16_t(uint16_t(const_of(b)));
            const Gp d = live_after(a) ? define() : define_from(a);
            a_.lea(d, ptr(from.r64(), sub ? -k : k));
            a_.movzx(d, d.r16());
            return;
        }
        const Gp d = define_from(a);
        alu(sub ? Alu::Sub : Alu::Add, d, a == b ? Ref(at_) : b, n.size);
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
        // a constant's high half says nothing about a word, so the short form will do for AND too
        const auto go = [&](const Gp& d, const auto& y) {
            if (n.op == IrOp::And) {
                a_.and_(d, y);
            } else if (n.op == IrOp::Or) {
                a_.or_(d, y);
            } else {
                a_.xor_(d, y);
            }
        };
        if (is_const(b)) {
            const Gp d = define_from(a);
            const uint32_t k = const_of(b);
            if (!flags_wanted(Ref(at_)) && n.size == 2) {  // 32 bits wide: no 16-bit immediate
                go(d, imm(int32_t(n.op == IrOp::And && (k & 0x8000) != 0 ? k | 0xFFFF'0000 : k)));
                ef_none();
                return;
            }
            go(sized(d, n.size), const_imm(b, n.size));
        } else {
            const Gp other = use(b);
            const Gp d = define_from(a);
            go(sized(d, n.size), sized(other, n.size));
        }
        ef_set(Ef::Value, Ref(at_));
    }

    void emit_divide(const Node& n) {
        const asmjit::Label out = a_.new_label();
        const bool is_signed = n.imm != 0;
        const Gp d = define();
        if (!is_signed) {
            fetch(ecx, n.b);
            fetch(eax, n.a);
            if (nodes_[n.a].size == 4) {
                a_.mov(edx, eax);
                a_.shr(edx, imm(16));
                a_.cmp(edx, ecx);  // the quotient fits if the upper half is below the divisor, which then is not 0
                a_.jae(out);
            } else {
                a_.test(ecx, ecx);
                a_.jz(out);
            }
            a_.xor_(edx, edx);
            a_.div(ecx);
            a_.mov(d, eax);
        } else {
            fetch(ecx, n.b);
            fetch(eax, n.a);
            a_.movsx(rcx, cx);
            a_.test(ecx, ecx);
            a_.jz(out);
            if (nodes_[n.a].size == 4) {
                a_.movsxd(rax, eax);
            } else {
                a_.movsx(rax, ax);
            }
            a_.cqo();
            a_.idiv(rcx);
            a_.movsx(d, ax);
            a_.cmp(d, eax);
            a_.jne(out);
            a_.movzx(d, ax);
        }
        a_.shl(edx, imm(16));
        a_.or_(d, edx);
        ef_none();
        off_line([&] {
            a_.bind(out);
            emit_exit(trace_.exits[n.exit]);
        });
    }

    void emit(const Node& n) {
        switch (n.op) {
            case IrOp::Const: case IrOp::Word: return;  // made where they are used
            case IrOp::Add: case IrOp::Sub: emit_arithmetic(n); return;
            case IrOp::And: case IrOp::Or: case IrOp::Xor: emit_logic(n); return;
            case IrOp::Shl: case IrOp::Shr: case IrOp::Sar: case IrOp::Rol: case IrOp::Ror: {
                const Gp d = define_from(n.a).r16();
                if (n.op == IrOp::Shl) {
                    a_.shl(d, imm(n.imm));
                } else if (n.op == IrOp::Shr) {
                    a_.shr(d.r32(), imm(n.imm));
                } else if (n.op == IrOp::Sar) {
                    a_.sar(d, imm(n.imm));
                } else if (n.op == IrOp::Rol) {
                    a_.rol(d, imm(n.imm));
                } else {
                    a_.ror(d, imm(n.imm));
                }
                if (n.op == IrOp::Shl || n.op == IrOp::Sar) {
                    ef_set(Ef::Value, Ref(at_));
                } else {
                    ef_none();
                }
                return;
            }
            case IrOp::Byte0: {
                const Gp d = define_from(n.a);
                a_.movzx(d, d.r8());
                return;
            }
            case IrOp::Byte1: {
                const Gp d = define_from(n.a);
                a_.shr(d, imm(8));
                ef_none();
                return;
            }
            case IrOp::SignExtend: {
                const Gp d = define_from(n.a);
                a_.movsx(d, d.r8());
                a_.movzx(d, d.r16());
                return;
            }
            case IrOp::WithByte0: {
                fetch(eax, n.b);
                const Gp d = define_from(n.a);
                a_.mov(d.r8(), al);
                return;
            }
            case IrOp::WithByte1: {
                fetch(eax, n.b);
                const Gp d = define_from(n.a);
                a_.movzx(d, d.r8());
                a_.shl(eax, imm(8));
                a_.or_(d, eax);
                ef_none();
                return;
            }
            case IrOp::WideShl: case IrOp::WideShr: case IrOp::WideSar: {
                fetch(ecx, n.b);
                a_.and_(ecx, imm(15));
                const Gp d = define_from(n.a);
                if (n.op == IrOp::WideShl) {
                    a_.shl(d, cl);
                } else if (n.op == IrOp::WideShr) {
                    a_.shr(d, cl);
                } else {
                    a_.sar(d, cl);
                }
                ef_none();
                return;
            }
            case IrOp::Pair: {
                fetch(eax, n.b);
                const Gp d = define_from(n.a);
                a_.shl(eax, imm(16));
                a_.or_(d, eax);
                ef_none();
                return;
            }
            case IrOp::Half0: {
                const Gp d = define_from(n.a);
                if (nodes_[n.a].size != 1) {
                    a_.movzx(d, d.r16());
                }
                return;
            }
            case IrOp::Half1: {
                const Gp d = define_from(n.a);
                a_.shr(d, imm(16));
                ef_none();
                return;
            }
            case IrOp::Mul: {
                fetch(ecx, n.b);
                const Gp d = define_from(n.a);
                if (n.imm != 0) {
                    a_.movsx(ecx, cx);
                    a_.movsx(d, d.r16());
                }
                a_.imul(d, ecx);
                ef_none();
                return;
            }
            case IrOp::Divide: emit_divide(n); return;
            case IrOp::Leading: {
                fetch(eax, n.a);
                const Gp d = define();
                a_.mov(edx, imm(15));
                a_.bsr(ecx, eax);
                a_.cmovz(ecx, edx);
                a_.xor_(ecx, imm(15));
                a_.mov(d, ecx);
                ef_none();
                return;
            }
            case IrOp::Bit: {
                const Gp d = define_from(n.a);
                if (n.imm != 0) {
                    a_.shr(d, imm(n.imm));
                }
                a_.and_(d, imm(1));
                ef_none();
                return;
            }
            case IrOp::WithBit: {
                fetch(eax, n.b);
                const Gp d = define_from(n.a);
                if (n.imm != 0) {
                    a_.shl(eax, imm(n.imm));
                }
                a_.and_(d, imm(0xFFFF & ~(1u << n.imm)));
                a_.or_(d, eax);
                ef_none();
                return;
            }
            case IrOp::FlagValue: {
                const CondCode cond = condition(n.carry);
                a_.set(cond, al);
                const Gp d = define();
                a_.movzx(d, al);
                return;
            }
            case IrOp::PswValue:
                store_flags(trace_.exits[n.exit].flags, true);
                if (needed_[at_]) {
                    a_.mov(define(), eax);
                }
                return;
            case IrOp::Load: {
                const Mem from = fixed_address(n);
                const Gp d = define();
                if (n.size == 4) {
                    a_.mov(d, from);
                } else {
                    a_.movzx(d, from);
                }
                return;
            }
            case IrOp::LoadNear: case IrOp::LoadFar: load_through(n); return;
            case IrOp::ReadDevice: {
                call_device(n, kOffRead);
                if (!uses_[at_].empty()) {
                    a_.movzx(define(), ax);
                }
                a_.test(eax, imm(int32_t(kLeave)));
                exit_if(CondCode::kNZ, n.exit);
                return;
            }
            case IrOp::Store: {
                const bool constant = is_const(n.c);
                Gp value;
                if (!constant) {
                    value = use(n.c);
                }
                const Mem to = fixed_address(n);
                if (constant) {
                    a_.mov(to, const_imm(n.c, n.size));
                } else {
                    a_.mov(to, sized(value, n.size));
                }
                return;
            }
            case IrOp::StoreNear: case IrOp::StoreFar: store_through(n); return;
            case IrOp::WriteDevice:
                call_device(n, kOffWrite);
                a_.test(eax, eax);
                exit_if(CondCode::kNZ, n.exit);
                return;
            case IrOp::CheckStack: {
                // unsigned: below the stack wraps to far above it
                const auto low = int32_t(n.imm);
                const int32_t span = int32_t(n.aux) - low;
                const int32_t room = int32_t(context_.stkun) - int32_t(context_.stkov) - span;
                if (room < 0) {
                    const asmjit::Label out = a_.new_label();
                    a_.jmp(out);
                    off_line([&] {
                        a_.bind(out);
                        emit_exit(trace_.exits[n.exit]);
                    });
                    return;
                }
                a_.lea(ecx, ptr(use(n.a).r64(), low - int32_t(context_.stkov)));
                a_.cmp(ecx, imm(room));
                ef_none();
                exit_if(CondCode::kA, n.exit);
                return;
            }
            case IrOp::Guard: {
                if (n.carry.kind == FlagKind::Const) {
                    if ((n.carry.bit != 0) != n.expect) {
                        const asmjit::Label out = a_.new_label();
                        a_.jmp(out);
                        off_line([&] {
                            a_.bind(out);
                            emit_exit(trace_.exits[n.exit]);
                        });
                    }
                    return;
                }
                const CondCode cond = condition(n.carry);
                exit_if(n.expect ? negate(cond) : cond, n.exit);
                return;
            }
            case IrOp::GuardSame:
                a_.cmp(in_register(n.a, eax), imm(n.aux));
                ef_none();
                exit_if(CondCode::kNZ, n.exit);
                return;
            case IrOp::GuardMemory: {
                const Mem word = fixed_address(n);
                a_.cmp(word, imm(n.size == 2 ? int32_t(int16_t(uint16_t(n.aux))) : int32_t(n.aux)));
                ef_none();
                exit_if(CondCode::kNZ, n.exit);
                return;
            }
            case IrOp::End: emit_exit(trace_.exits[n.exit]); return;
            case IrOp::EndDynamic: {
                // (its operand is read before the guest's words are written: it may be one of them)
                fetch(eax, n.a);
                a_.and_(eax, imm(int32_t(n.aux)));
                if (n.imm != 0) {
                    a_.or_(eax, imm(n.imm));
                }
                a_.mov(move_slot(kMoveSlots - 1), eax);
                ef_none();
                const Exit& e = trace_.exits[n.exit];
                store_guest(e);
                refund(e);
                a_.mov(eax, move_slot(kMoveSlots - 1));
                a_.lea(ecx, ptr(rax, -int32_t(kFlashBase)));
                a_.test(eax, imm(1));
                const asmjit::Label out = a_.new_label();
                a_.jnz(out);
                a_.cmp(ecx, imm(kFlashSize));
                a_.jae(out);
                a_.mov(rdx, imm(uint64_t(reinterpret_cast<uintptr_t>(entries_))));
                a_.jmp(Mem(rdx, rcx, 2, 0, 8));
                a_.bind(out);
                a_.jmp(imm(uint64_t(reinterpret_cast<uintptr_t>(stubs_.no_trace))));
                return;
            }
        }
    }

    struct PendingLink {
        std::unique_ptr<Link> link;
        asmjit::Label after_jump;
    };

    const Stubs& stubs_;
    const Context& context_;
    const Trace& trace_;
    const std::vector<Node>& nodes_;
    const Tier tier_;
    void* const* const entries_;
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

    // no trace at the pc in eax
    const asmjit::Label no_trace = a.new_label();
    a.bind(no_trace);
    a.mov(Mem(kCore, kOffPc, 4), eax);

    const asmjit::Label leave = a.new_label();
    a.bind(leave);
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
        throw sim::jit::JitError("c166 jit: no room for the entry code");
    }
    Stubs out;
    std::memcpy(&out.enter, &base, sizeof(base));
    out.leave = base + code.label_offset_from_base(leave);
    out.no_trace = base + code.label_offset_from_base(no_trace);
    return out;
}

std::unique_ptr<Compiled> emit_trace(sim::jit::CodeMemory& memory, const Stubs& stubs, const Context& context,
                                     const Trace& trace, Tier tier, void* const* entries) {
    return Emitter(stubs, context, trace, tier, entries).run(memory);
}

}  // namespace sim::c166::jit

#else

#include "common/jit/jit_error.h"

namespace sim::c166::jit {

// No backend for this host: the machine never asks for a trace (kHostHasJit).
Stubs emit_stubs(sim::jit::CodeMemory&) {
    throw sim::jit::JitError("c166 jit: no backend for this host");
}
std::unique_ptr<Compiled> emit_trace(sim::jit::CodeMemory&, const Stubs&, const Context&, const Trace&, Tier, void* const*) {
    return nullptr;
}

}  // namespace sim::c166::jit

#endif
