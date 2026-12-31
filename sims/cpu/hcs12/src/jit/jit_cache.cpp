// x86-64 code for the CPU12's, by asmjit.
//
// Registers, from a block to the next:
//
//   ebx  D (bl is B, bh is A)      r12d X      r13d Y      r14d SP      each with its upper bits clear
//   r15  the FlatMemory            rbp  the budget: cycles to the limit, less those the running block was charged
//   esi  Z, as a value that is 0 when it is set      edi  N, in the sign      r8d  V      r9d  C, each 0 or 1
//   H is in FlatMemory::half_carry; S, X and I stay in CpuState::ccr, because only a step changes them
//   eax  scratch within a few instructions; ecx, edx, r10d, r11d hold values within one CPU12 instruction
//
// An access to a known device's address is a call to the environment, made in its place in the instruction (access()).
// Otherwise an instruction looks at the tag of every address it is going to use before it changes anything. Where one is not plain
// memory, all of the instruction is the interpreter's (a step), from the state it began in.
#if defined(__x86_64__)

#include <algorithm>
#include <array>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <asmjit/core.h>
#include <asmjit/x86.h>
#include <spdlog/spdlog.h>

#include "common/jit/jit_error.h"
#include "expressions.h"
#include "hcs12/jit/jit_engine.h"

namespace sim::hcs12::jit {

namespace {

using namespace asmjit::x86;
using asmjit::imm;
using asmjit::Label;

const Gp kD = ebx, kX = r12d, kY = r13d, kSp = r14d;
const Gp kMemory = r15;
const Gp kBudget = rbp;
const Gp kZero = esi, kNegative = edi, kOverflow = r8d, kCarry = r9d;
const std::array<Gp, 4> kScratch{ecx, edx, r10d, r11d};

constexpr unsigned kMostBlocks = 64;  // translated together
constexpr unsigned kMostInsns = 48;   // in a block

constexpr int32_t kHalfCarry = int32_t(offsetof(FlatMemory, half_carry));
constexpr int32_t kAttention = int32_t(offsetof(FlatMemory, attention));
constexpr int32_t kPassed = int32_t(offsetof(FlatMemory, passed));
static_assert(offsetof(FlatMemory, bytes) == 0);

void check(asmjit::Error error, const char* what) {
    if (error != asmjit::Error::kOk) {
        throw sim::jit::JitError(std::string("hcs12 jit: ") + what + " failed");
    }
}
class Thrower final : public asmjit::ErrorHandler {
   public:
    void handle_error(asmjit::Error, const char* message, asmjit::BaseEmitter*) override {
        throw sim::jit::JitError(std::string("hcs12 jit: ") + message);
    }
};

const void* address_of(const std::byte* p) {
    return p;
}

// Null when the memory is full.
const std::byte* install(sim::jit::CodeMemory& memory, asmjit::CodeHolder& code) {
    check(code.flatten(), "flatten");
    auto scope = memory.make_writable();
    const auto span = scope.allocate(code.code_size());
    if (!span) {
        return nullptr;
    }
    const std::byte* const runs_at = memory.executable_address(span->data());
    check(code.relocate_to_base(uint64_t(reinterpret_cast<uintptr_t>(runs_at))), "relocate");
    check(code.copy_flattened_data(span->data(), span->size()), "copy");
    return runs_at;
}

uint64_t number(const void* p) {
    return uint64_t(reinterpret_cast<uintptr_t>(p));
}

struct Edge {
    uint16_t to = 0;
    uint32_t cycles = 0;  // on the way
};

struct PlannedInsn {
    const Insn* in = nullptr;
    uint16_t pc = 0;
    std::optional<Effects> effects;  // none: a step
    uint8_t live = 0;                // the flags someone looks at after it, but in the careful copy, where it is all
    bool guarded = false;            // every address it makes is one that the block's guard has looked at
    bool direct = false;             // it calls the environment for its accesses to devices
};

// Tags of four addresses from a register's value at the block's start on, and which bits of them have to be clear.
struct Guard {
    Reg base = Reg::X;
    int offset = 0;
    uint32_t mask = 0;
};

struct PlannedBlock {
    uint16_t pc = 0;
    uint32_t cycles = 0;
    std::vector<PlannedInsn> insns;
    std::vector<Guard> guards;
    Label body;
    Label leave;    // the budget is too small, or the guard found something: it is given back, and to the careful copy
    Label careful;
};

// Whether the interpreter's instruction leaves the way, or what comes after it needs run_core's look.
bool ends_block(Op op) {
    switch (op) {
        case Op::Call: case Op::Rtc: case Op::Rti: case Op::Swi: case Op::Trap: case Op::Wai: case Op::Stop:
        case Op::Andcc: case Op::Tfr: case Op::Exg: case Op::Pul:
            return true;
        case Op::Nop: case Op::Bra: case Op::Brn: case Op::Bhi: case Op::Bls: case Op::Bcc: case Op::Bcs: case Op::Bne:
        case Op::Beq: case Op::Bvc: case Op::Bvs: case Op::Bpl: case Op::Bmi: case Op::Bge: case Op::Blt: case Op::Bgt:
        case Op::Ble: case Op::Dbeq: case Op::Dbne: case Op::Tbeq: case Op::Tbne: case Op::Ibeq: case Op::Ibne:
        case Op::Brset: case Op::Brclr: case Op::Jmp: case Op::Jsr: case Op::Bsr: case Op::Rts: case Op::Ld:
        case Op::St: case Op::Add: case Op::Adc: case Op::Sub: case Op::Sbc: case Op::Cmp: case Op::And: case Op::Bit:
        case Op::Eor: case Op::Or: case Op::Maxr: case Op::Minr: case Op::Maxm: case Op::Minm: case Op::Lea:
        case Op::Psh: case Op::Inr: case Op::Der: case Op::Neg: case Op::Com: case Op::Inc: case Op::Dec: case Op::Lsr:
        case Op::Rol: case Op::Ror: case Op::Asr: case Op::Asl: case Op::Clr: case Op::Tst: case Op::Bset: case Op::Bclr:
        case Op::Lsrd: case Op::Asld: case Op::Mov: case Op::Mul: case Op::Emul: case Op::Emuls: case Op::Idiv:
        case Op::Idivs: case Op::Fdiv: case Op::Ediv: case Op::Edivs: case Op::Emacs: case Op::Daa: case Op::Tbl:
        case Op::Etbl: case Op::Mem: case Op::Rev: case Op::Revw: case Op::Wav: case Op::Wavr: case Op::Orcc: case Op::Bgnd:
            return false;
    }
    return true;
}

// From a CCR in edx, which it uses up.
void load_flags(Assembler& a) {
    a.mov(kCarry, edx);
    a.and_(kCarry, imm(ccr::kC));
    a.mov(kOverflow, edx);
    a.shr(kOverflow, imm(1));
    a.and_(kOverflow, imm(1));
    a.mov(kNegative, edx);
    a.shl(kNegative, imm(28));
    a.mov(kZero, edx);
    a.not_(kZero);
    a.and_(kZero, imm(ccr::kZ));
    a.shr(edx, imm(1));
    a.mov(byte_ptr(kMemory, kHalfCarry), dl);
}

}  // namespace

bool host_supported() {
    return true;
}

// Translates a block and what it leads to, as far as that is known.
class Translator {
   public:
    using Decode = std::function<const Insn&(uint16_t)>;

    Translator(JitCache& cache, const FlatMemory& memory, const Decode& decode) : cache_(cache), memory_(memory), decode_(decode) {
        code_.set_error_handler(&thrower_);
        check(code_.init(asmjit::Environment::host()), "init");
        check(code_.attach(&a_), "attach");
    }

    // False when the code memory is full.
    bool translate(uint16_t pc) {
        plan(pc);
        for (size_t k = 0; k < order_.size(); k++) {
            next_block_ = k + 1 < order_.size() ? order_[k + 1] : -1;
            emit(blocks_.at(order_[k]));
        }
        next_block_ = -1;
        for (size_t k = 0; k < cold_.size(); k++) {  // (they may add to it)
            const auto cold = std::move(cold_[k]);
            cold();
        }
        const std::byte* const at = install(cache_.memory_, code_);
        if (at == nullptr) {
            return false;
        }
        for (const auto& [start, block] : blocks_) {
            cache_.blocks_[start] = {address_of(at + code_.label_offset_from_base(block.body)), block.cycles,
                                     address_of(at + code_.label_offset_from_base(block.careful))};
            cache_.table_[start] = at + code_.label_offset_from_base(gates_.at(start));
            cache_.resume_[start] = cache_.table_[start];
        }
        for (const auto& [resumed, label] : resumes_) {
            if (cache_.blocks_[resumed].body == nullptr) {
                cache_.resume_[resumed] = at + code_.label_offset_from_base(label);
            }
        }
        cache_.stats.blocks += blocks_.size();
        cache_.stats.code_bytes += code_.code_size();
        return true;
    }

   private:
    // ---------------------------------------------------------------------------------- what to translate
    bool is_code(uint16_t pc, unsigned length) const {
        for (unsigned k = 0; k < length; k++) {
            if (memory_.tag(uint32_t{pc} + k) != Region::Flash) {
                return false;
            }
        }
        return true;
    }
    bool wants(uint16_t pc) const {
        return cache_.blocks_[pc].body == nullptr && !blocks_.contains(pc) && is_code(pc, 1);
    }

    void plan(uint16_t start) {
        std::vector<uint16_t> todo{start};
        while (!todo.empty() && order_.size() < kMostBlocks) {
            const uint16_t pc = todo.back();
            todo.pop_back();
            if (!wants(pc)) {
                continue;
            }
            const PlannedBlock& block = plan_block(pc);
            if (block.insns.empty()) {  // (it runs off the flash)
                blocks_.erase(pc);
                continue;
            }
            order_.push_back(pc);
            // what follows without a jump is looked at next, and so comes next
            const PlannedInsn& last = block.insns.back();
            const bool conditional = last.effects && last.effects->condition != kNoNode && !never(*last.effects);
            const bool always = last.effects && (last.effects->jump != kNoNode || is_always(*last.effects));
            if (conditional) {
                todo.push_back(last.in->target);
            } else if (last.effects && last.effects->jump != kNoNode) {
                const Node& to = last.effects->nodes[size_t(last.effects->jump)];
                if (to.kind == NodeKind::Constant) {
                    todo.push_back(uint16_t(to.number));
                }
            }
            if (!always && (last.effects || !ends_block(last.in->op))) {
                todo.push_back(last.in->next);
            }
        }
    }
    static bool is_known(const Effects& e, bool taken) {
        if (e.condition == kNoNode) {
            return false;
        }
        const FlagNode& f = e.flags[size_t(e.condition)];
        return f.kind == FlagKind::Known && ((f.number != 0) == e.when) == taken;
    }
    static bool is_always(const Effects& e) { return is_known(e, true); }
    static bool never(const Effects& e) { return is_known(e, false); }

    PlannedBlock& plan_block(uint16_t pc) {
        PlannedBlock& block = blocks_[pc];
        block.pc = pc;
        block.body = a_.new_label();
        block.leave = a_.new_label();
        block.careful = a_.new_label();
        gates_[pc] = a_.new_label();
        uint16_t at = pc;
        while (block.insns.size() < kMostInsns) {
            if (at != pc && (blocks_.contains(at) || cache_.blocks_[at].body != nullptr)) {
                break;  // it goes on in a block that there is
            }
            if (!is_code(at, 1)) {
                break;
            }
            const Insn& in = decode_(at);
            if (!is_code(at, in.length) || in.next < at) {
                break;
            }
            PlannedInsn p{.in = &in, .pc = at, .effects = effects_of(in)};
            if (p.effects && touches_a_device(*p.effects)) {
                p.direct = can_be_direct(*p.effects);
                if (!p.direct) {
                    p.effects->loads.clear();  // (what it does is looked at for its control flow alone)
                    always_steps_.insert(at);
                }
            }
            const bool ends = p.effects ? p.effects->condition != kNoNode || p.effects->jump != kNoNode : ends_block(in.op);
            block.cycles += in.cycles;
            block.insns.push_back(std::move(p));
            at = in.next;
            if (ends) {
                break;
            }
        }
        plan_guards(block);
        uint8_t live = 0xFF;
        for (size_t k = block.insns.size(); k-- > 0;) {
            PlannedInsn& p = block.insns[k];
            p.live = p.direct ? uint8_t{0xFF} : live;  // (the block may be left behind one that is direct)
            const bool steps = !p.effects || (may_step(p) && !p.guarded);
            live = steps ? uint8_t{0xFF} : uint8_t((p.live & ~p.effects->flags_set) | p.effects->flags_used);
        }
        return block;
    }

    // What the block reaches from X, Y and SP by constants is looked at once, where the block begins. Behind that, those
    // instructions cannot turn out to be the interpreter's, so the flags they leave to nobody need not be worked out:
    // most of what a compiler makes of 32-bit arithmetic. (Nothing in a block turns memory into something else: what
    // turns a page is a step, and leaves.)
    void plan_guards(PlannedBlock& block) {
        constexpr int kReach = int(FlatMemory::kBelow) / 2;
        struct Address {
            Reg base;  // its value at the block's start
            int offset;
        };
        std::map<Reg, std::optional<Address>> now{{Reg::X, Address{Reg::X, 0}}, {Reg::Y, Address{Reg::Y, 0}}, {Reg::Sp, Address{Reg::Sp, 0}}};
        std::map<Reg, std::map<int, uint8_t>> wanted;  // offset: the tag's bits that have to be clear
        for (PlannedInsn& p : block.insns) {
            if (!p.effects) {
                now[Reg::X] = now[Reg::Y] = now[Reg::Sp] = std::nullopt;
                continue;
            }
            const Effects& e = *p.effects;
            const auto address = [&](NodeId id) -> std::optional<Address> {
                const Node* n = &e.nodes[size_t(id)];
                int offset = 0;
                if (n->kind == NodeKind::Step && n->size == 2) {
                    offset = int16_t(uint16_t(n->number));
                    n = &e.nodes[size_t(n->a)];
                }
                if (n->kind != NodeKind::Register || !now.contains(n->reg) || !now[n->reg]) {
                    return std::nullopt;
                }
                const Address a{now[n->reg]->base, now[n->reg]->offset + offset};
                return a.offset > -kReach && a.offset < kReach ? std::optional(a) : std::nullopt;
            };
            struct Access {
                NodeId at;
                unsigned size;
                Region most;
            };
            std::vector<Access> accesses;
            if (!always_steps_.contains(p.pc)) {
                for (const NodeId id : e.loads) {
                    accesses.push_back({e.nodes[size_t(id)].a, e.nodes[size_t(id)].size, Region::Flash});
                }
                if (e.store_at != kNoNode) {
                    accesses.push_back({e.store_at, e.store_size, Region::Ram});
                }
                std::erase_if(accesses, [&](const Access& a) { return e.nodes[size_t(a.at)].kind == NodeKind::Constant; });
            }
            p.guarded = !accesses.empty() && std::ranges::all_of(accesses, [&](const Access& a) { return address(a.at).has_value(); });
            for (size_t k = 0; p.guarded && k < accesses.size(); k++) {
                const Address a = *address(accesses[k].at);
                // (a register that went past an end of the 64 KB on the way holds something else than the sum here)
                const Node& at = e.nodes[size_t(accesses[k].at)];
                const Address from = *now[at.kind == NodeKind::Register ? at.reg : e.nodes[size_t(at.a)].reg];
                if (from.offset != 0) {
                    wanted[from.base][from.offset] |= uint8_t(Region::Unmapped);
                }
                for (unsigned byte = 0; byte < accesses[k].size; byte++) {
                    wanted[a.base][a.offset + int(byte)] |= uint8_t(~uint8_t(accesses[k].most));
                }
            }
            const auto after = [&](Reg reg, NodeId id) { return id == kNoNode ? now[reg] : address(id); };
            const auto x = after(Reg::X, e.x), y = after(Reg::Y, e.y), sp = after(Reg::Sp, e.sp);
            now[Reg::X] = x;
            now[Reg::Y] = y;
            now[Reg::Sp] = sp;
        }
        for (const auto& [base, tags] : wanted) {
            for (const auto& [offset, bits] : tags) {
                if (block.guards.empty() || block.guards.back().base != base || offset >= block.guards.back().offset + 4) {
                    block.guards.push_back({base, offset, 0});
                }
                block.guards.back().mask |= uint32_t{bits} << (8 * (offset - block.guards.back().offset));
            }
        }
    }
    // At an address that is in the instruction.
    bool is_plain(const Effects& e, NodeId at, unsigned size, Region most) const {
        const Node& n = e.nodes[size_t(at)];
        for (unsigned k = 0; k < size && n.kind == NodeKind::Constant; k++) {
            if (memory_.tag(n.number + k) > most) {  // (behind $FFFF is nothing: a word there wraps)
                return false;
            }
        }
        return true;
    }
    bool touches_a_device(const Effects& e) const {
        return !std::ranges::all_of(e.loads, [&](NodeId id) {
            const Node& n = e.nodes[size_t(id)];
            return is_plain(e, n.a, n.size, Region::Flash);
        }) || (e.store_at != kNoNode && !is_plain(e, e.store_at, e.store_size, Region::Ram));
    }
    // Every address known, so that no look can send it to the interpreter when a device has been read already; and nothing
    // to go to, because behind it the block may have to be left.
    static bool can_be_direct(const Effects& e) {
        const auto is_known = [&](NodeId at) { return e.nodes[size_t(at)].kind == NodeKind::Constant; };
        return e.condition == kNoNode && e.jump == kNoNode && (e.store_at == kNoNode || is_known(e.store_at)) &&
               std::ranges::all_of(e.loads, [&](NodeId id) { return is_known(e.nodes[size_t(id)].a); });
    }
    bool may_step(const PlannedInsn& p) const {
        const Effects& e = *p.effects;
        const auto varies = [&](NodeId at) { return e.nodes[size_t(at)].kind != NodeKind::Constant; };
        return always_steps_.contains(p.pc) || (e.store_at != kNoNode && varies(e.store_at)) ||
               std::ranges::any_of(e.loads, [&](NodeId id) { return varies(e.nodes[size_t(id)].a); });
    }

    // ---------------------------------------------------------------------------------- blocks
    void emit(PlannedBlock& block) {
        a_.bind(block.body);
        for (const Guard& g : block.guards) {
            const Gp& base = g.base == Reg::X ? kX : g.base == Reg::Y ? kY : kSp;
            a_.test(dword_ptr(kMemory, base.r64(), 0, int32_t(FlatMemory::tags_offset()) + g.offset), imm(int32_t(g.mask)));
            a_.jnz(block.leave);
        }
        cold_.push_back([this, &block] {
            a_.bind(gates_.at(block.pc));
            a_.sub(kBudget, imm(block.cycles));
            a_.jge(block.body);
            a_.bind(block.leave);
            a_.add(kBudget, imm(block.cycles));
            a_.bind(block.careful);
            emit_insns(block, true);
        });
        emit_insns(block, false);
    }
    void leave_at(uint16_t pc) {
        a_.mov(eax, imm(pc));
        a_.jmp(imm(number(cache_.leave_)));
    }

    // The careful copy has the cycles of one instruction charged at a time.
    void emit_insns(const PlannedBlock& block, bool careful) {
        uint32_t left = block.cycles;
        compared_ = false;
        for (size_t k = 0; k < block.insns.size(); k++) {
            const PlannedInsn& p = block.insns[k];
            const bool last = k + 1 == block.insns.size();
            left -= p.in->cycles;
            const uint32_t after_it = careful ? 0 : left;
            step_info_ = {.insn = *p.in, .pc = p.pc, .charged = p.in->cycles + after_it, .after = after_it};
            if (careful) {
                const Label resume = a_.new_label();
                const Label out = a_.new_label();
                a_.bind(resume);
                resumes_.emplace_back(p.pc, resume);
                a_.test(kBudget, kBudget);
                a_.jle(out);
                a_.sub(kBudget, imm(p.in->cycles));
                cold_.push_back([this, out, pc = p.pc] {
                    a_.bind(out);
                    leave_at(pc);
                });
            }
            const Label after = a_.new_label();
            // A branch right behind a comparison uses the host's flags, which a step does not leave.
            const PlannedInsn* const branch = !careful && !last && k + 2 == block.insns.size() && compares(p) && follows_compare(block.insns[k + 1])
                                                  ? &block.insns[k + 1] : nullptr;
            emit(p, after, careful);
            if (branch != nullptr) {
                compared_ = true;
                cold_.push_back([this, after, branch] {
                    a_.bind(after);
                    emit_branch(*branch);
                });
            } else {
                a_.bind(after);
                compared_ = false;
            }
            if (last) {
                const bool goes = p.effects ? p.effects->condition != kNoNode || p.effects->jump != kNoNode : ends_block(p.in->op);
                if (!goes) {
                    follow({p.in->next, 0});
                }
            }
        }
    }

    // To a block, by whichever way it is known.
    void follow(Edge edge) {
        const auto planned = blocks_.find(edge.to);
        const JitCache::Block& known = cache_.blocks_[edge.to];
        if (planned != blocks_.end()) {
            const PlannedBlock& b = planned->second;
            a_.sub(kBudget, imm(b.cycles + edge.cycles));
            a_.jl(b.leave);
            if (next_block_ != edge.to) {
                a_.jmp(b.body);
            }
        } else if (known.body != nullptr) {
            const Label leave = a_.new_label();
            a_.sub(kBudget, imm(known.cycles + edge.cycles));
            a_.jl(leave);
            a_.jmp(imm(number(known.body)));
            cold_.push_back([this, leave, known] {
                a_.bind(leave);
                a_.add(kBudget, imm(known.cycles));
                a_.jmp(imm(number(known.careful)));
            });
        } else {
            if (edge.cycles != 0) {
                a_.sub(kBudget, imm(edge.cycles));
            }
            a_.mov(eax, imm(edge.to));
            go();
        }
    }
    // To the pc in eax.
    void go(bool resuming = false) {
        a_.mov(r11, imm(number((resuming ? cache_.resume_ : cache_.table_).data())));
        a_.jmp(qword_ptr(r11, rax, 3));
    }

    const StepInfo* keep_step(bool goes) {
        step_info_.goes = goes;
        cache_.steps_.push_back(step_info_);
        return &cache_.steps_.back();
    }
    void step(const PlannedInsn& p) {
        const bool goes = p.effects ? p.effects->condition != kNoNode || p.effects->jump != kNoNode : ends_block(p.in->op);
        a_.mov(r10, imm(number(keep_step(goes))));
        if (goes) {
            a_.jmp(imm(number(cache_.step_and_go_)));
        } else {
            a_.call(imm(number(cache_.step_)));
        }
    }

    // The one instruction written here a second time (execute_insn has it for the interpreter), because interrupts are what
    // a controller's firmware mostly does: CCR, B, A, X, Y and the pc off the stack. X can be cleared, not set. An
    // interrupt that waits is taken next, by the engine's loop.
    void return_from_interrupt(const PlannedInsn& p) {
        constexpr int32_t kFrame = 9;
        const Label slow = a_.new_label();
        const auto tags = int32_t(FlatMemory::tags_offset());
        a_.mov(rcx, imm(0x0101'0101'0101'0101 * uint64_t(uint8_t(~uint8_t(Region::Flash)))));
        a_.test(qword_ptr(kMemory, kSp.r64(), 0, tags), rcx);
        a_.jnz(slow);
        a_.test(byte_ptr(kMemory, kSp.r64(), 0, tags + kFrame - 1), imm(uint8_t(~uint8_t(Region::Flash))));
        a_.jnz(slow);
        cold_.push_back([this, &p, slow, info = step_info_] {
            a_.bind(slow);
            step_info_ = info;
            step(p);
        });

        a_.mov(r10, qword_ptr(rsp));  // the Context
        a_.mov(r11, qword_ptr(r10, offsetof(Context, state)));
        a_.movzx(ecx, byte_ptr(r11, offsetof(CpuState, ccr)));
        a_.or_(ecx, imm(uint8_t(~ccr::kX)));
        a_.and_(cl, byte_ptr(kMemory, kSp.r64()));
        a_.mov(byte_ptr(r11, offsetof(CpuState, ccr)), cl);
        a_.movzx(kD, word_ptr(kMemory, kSp.r64(), 0, 1));  // (B is first)
        a_.movzx(kX, word_ptr(kMemory, kSp.r64(), 0, 3));
        a_.rol(kX.r16(), imm(8));
        a_.movzx(kY, word_ptr(kMemory, kSp.r64(), 0, 5));
        a_.rol(kY.r16(), imm(8));
        a_.movzx(eax, word_ptr(kMemory, kSp.r64(), 0, 7));
        a_.rol(ax, imm(8));
        a_.add(kSp, imm(kFrame));
        a_.movzx(kSp, kSp.r16());
        a_.mov(edx, ecx);
        load_flags(a_);

        const Label go_on = a_.new_label();
        a_.test(cl, imm(ccr::kI));
        a_.jnz(go_on);
        a_.mov(r11, qword_ptr(r10, offsetof(Context, irq_lines)));
        a_.cmp(qword_ptr(r11), imm(0));
        a_.jne(imm(number(cache_.leave_)));
        a_.bind(go_on);
        go(true);
    }

    // ---------------------------------------------------------------------------------- one instruction
    void emit(const PlannedInsn& p, const Label& after, bool careful) {
        if (p.in->op == Op::Rti) {
            return_from_interrupt(p);
            return;
        }
        if (!p.effects || always_steps_.contains(p.pc)) {
            step(p);
            return;
        }
        e_ = &*p.effects;
        live_ = careful ? uint8_t{0xFF} : p.live;
        looks_ = careful || !p.guarded;
        if (p.in->op == Op::Maxr || p.in->op == Op::Minr || p.in->op == Op::Maxm || p.in->op == Op::Minm) {
            live_ |= ccr::kC;  // which they choose by
        }
        at_.assign(e_->nodes.size(), std::nullopt);
        free_ = (1u << kScratch.size()) - 1;
        count_uses();

        slow_ = a_.new_label();
        slow_used_ = false;
        memory_accesses();
        values(p);
        if (p.direct) {
            const Label stop = a_.new_label();
            a_.cmp(byte_ptr(kMemory, kAttention), imm(0));
            a_.jne(stop);
            cold_.push_back([this, stop, next = p.in->next, rest = step_info_.after] {
                a_.bind(stop);
                a_.mov(byte_ptr(kMemory, kAttention), imm(0));
                a_.add(kBudget, imm(rest));
                leave_at(next);
            });
        }

        if (slow_used_) {
            cold_.push_back([this, &p, after, slow = slow_, info = step_info_] {
                a_.bind(slow);
                step_info_ = info;
                step(p);
                const bool goes = p.effects->condition != kNoNode || p.effects->jump != kNoNode;
                if (!goes) {
                    a_.jmp(after);
                }
            });
        }
    }

    const Node& node(NodeId id) const { return e_->nodes[size_t(id)]; }
    const FlagNode& flag(FlagId id) const { return e_->flags[size_t(id)]; }

    // ---- registers for values
    void count_uses() {
        uses_.assign(e_->nodes.size(), 0);
        const auto use = [&](NodeId id) {
            if (id != kNoNode) {
                uses_[size_t(id)]++;
            }
        };
        std::vector<bool> flag_used(e_->flags.size(), false);
        const auto use_flag = [&](auto& self, FlagId id) -> void {
            if (id == kNoNode || flag_used[size_t(id)]) {
                return;
            }
            flag_used[size_t(id)] = true;
            const FlagNode& f = flag(id);
            if (f.kind == FlagKind::Carry || f.kind == FlagKind::Half || f.kind == FlagKind::Overflow) {
                use(f.node);
                return;
            }
            use(f.node);
            self(self, f.f);
            self(self, f.g);
        };
        for (const NodeId id : {e_->store_at, e_->store_value, e_->d, e_->a, e_->b, e_->x, e_->y, e_->sp, e_->jump}) {
            use(id);
        }
        const uint8_t set = e_->flags_set & live_;
        for (const auto& [mask, id] : {std::pair{ccr::kH, e_->status.h}, std::pair{ccr::kN, e_->status.n}, std::pair{ccr::kZ, e_->status.z},
                                       std::pair{ccr::kV, e_->status.v}, std::pair{ccr::kC, e_->status.c}}) {
            if ((set & mask) != 0) {
                use_flag(use_flag, id);
            }
        }
        use_flag(use_flag, e_->condition);
        // (nodes are made after what they are made of)
        for (size_t k = e_->nodes.size(); k-- > 0;) {
            const Node& n = e_->nodes[k];
            if (uses_[k] != 0 || n.kind == NodeKind::Load) {
                use(n.a);
                use(n.b);
                use_flag(use_flag, n.flag);
            }
        }
    }
    static bool is_scratch(const Gp& r) {
        return std::ranges::any_of(kScratch, [&](const Gp& s) { return s.id() == r.id(); });
    }
    Gp take() {
        for (size_t k = 0; k < kScratch.size(); k++) {
            if ((free_ & (1u << k)) != 0) {
                free_ &= ~(1u << k);
                return kScratch[k];
            }
        }
        throw sim::jit::JitError("hcs12 jit: an instruction with too many values");
    }
    void release(const Gp& r) {
        for (size_t k = 0; k < kScratch.size(); k++) {
            if (kScratch[k].id() == r.id()) {
                free_ |= 1u << k;
            }
        }
    }
    void used(NodeId id) {
        if (--uses_[size_t(id)] == 0 && at_[size_t(id)] && is_scratch(*at_[size_t(id)])) {
            release(*at_[size_t(id)]);
        }
    }

    static std::optional<Gp> home(Reg r) {
        switch (r) {
            case Reg::D: return kD;
            case Reg::X: return kX;
            case Reg::Y: return kY;
            case Reg::Sp: return kSp;
            case Reg::A: case Reg::B: case Reg::Ccr: case Reg::Tmp: case Reg::Pc: break;
        }
        return std::nullopt;
    }
    void copy_leaf(const Gp& to, Reg r) {
        if (r == Reg::A) {
            a_.mov(to, kD);
            a_.shr(to, imm(8));
        } else if (r == Reg::B) {
            a_.movzx(to, bl);
        } else {
            a_.mov(to, *home(r));
        }
    }
    // The value in some register, with its upper bits clear. The caller has one use of it, and gives it back with used().
    Gp value(NodeId id) {
        const Node& n = node(id);
        if (at_[size_t(id)]) {
            return *at_[size_t(id)];
        }
        if (n.kind == NodeKind::Register) {
            if (const auto r = home(n.reg)) {
                return *r;
            }
        }
        const Gp to = n.kind == NodeKind::Constant || n.kind == NodeKind::Register ? take() : into(id, std::nullopt);
        if (n.kind == NodeKind::Constant) {
            a_.mov(to, imm(n.number));
        } else if (n.kind == NodeKind::Register) {
            copy_leaf(to, n.reg);
        }
        at_[size_t(id)] = to;
        return to;
    }
    // A register that holds `id` and may be written over.
    Gp own(NodeId id, std::optional<Gp> wanted) {
        const Node& n = node(id);
        if (!wanted && at_[size_t(id)] && uses_[size_t(id)] == 1 && is_scratch(*at_[size_t(id)])) {
            const Gp r = *at_[size_t(id)];
            uses_[size_t(id)]--;  // (it is not given back: it is the new value's)
            return r;
        }
        if (!at_[size_t(id)] && n.kind != NodeKind::Register && n.kind != NodeKind::Constant) {
            if (uses_[size_t(id)] == 1) {
                uses_[size_t(id)]--;
                return into(id, wanted);
            }
            value(id);
        }
        const Gp to = wanted ? *wanted : take();
        if (at_[size_t(id)]) {
            a_.mov(to, *at_[size_t(id)]);
        } else if (n.kind == NodeKind::Constant) {
            a_.mov(to, imm(n.number));
        } else {
            copy_leaf(to, n.reg);
        }
        used(id);
        return to;
    }
    static Gp sized(const Gp& r, unsigned size) { return size == 1 ? r.r8() : size == 2 ? r.r16() : r; }

    template <class Register, class Immediate>
    void with_operand(NodeId id, unsigned size, Register&& in_register, Immediate&& immediate) {
        const Node& n = node(id);
        if (n.kind == NodeKind::Constant) {
            immediate(size == 1 ? int32_t(int8_t(n.number)) : size == 2 ? int32_t(int16_t(n.number)) : int32_t(n.number));
            used(id);
        } else if (n.kind == NodeKind::Register && n.reg == Reg::B && size == 1) {
            in_register(bl);
            used(id);
        } else {
            in_register(sized(value(id), size));
            used(id);
        }
    }

    // Makes the value, in `wanted` if there is one.
    Gp into(NodeId id, std::optional<Gp> wanted) {
        const Node& n = node(id);
        const unsigned s = n.size;
        const auto unary = [&](auto&& f) {
            const Gp r = own(n.a, wanted);
            f(r);
            return r;
        };
        switch (n.kind) {
            case NodeKind::Add: case NodeKind::Subtract: return arithmetic(id, wanted);
            case NodeKind::And: case NodeKind::Or: case NodeKind::Xor: {
                const Gp r = own(n.a, wanted);
                const auto apply = [&](const auto& by) {
                    if (n.kind == NodeKind::And) {
                        a_.and_(r, by);
                    } else if (n.kind == NodeKind::Or) {
                        a_.or_(r, by);
                    } else {
                        a_.xor_(r, by);
                    }
                };
                if (node(n.b).kind == NodeKind::Constant) {
                    apply(imm(node(n.b).number));
                } else {
                    apply(value(n.b));
                }
                used(n.b);
                return r;
            }
            case NodeKind::Step:
                if (s == 2) {
                    const Gp from = value(n.a);
                    used(n.a);
                    const Gp to = wanted ? *wanted : take();
                    a_.lea(to, dword_ptr(from.r64(), int16_t(n.number)));
                    a_.movzx(to, to.r16());
                    return to;
                }
                return unary([&](const Gp& r) { a_.add(r.r8(), imm(int8_t(n.number))); });
            case NodeKind::Shift:
                return unary([&](const Gp& r) {
                    const Gp v = sized(r, s);
                    if (n.flag != kNoNode) {
                        a_.bt(kCarry, imm(0));
                    }
                    switch (n.shift) {
                        case ShiftKind::Left: a_.shl(v, imm(1)); break;
                        case ShiftKind::Right: a_.shr(v, imm(1)); break;
                        case ShiftKind::RightSigned: a_.sar(v, imm(1)); break;
                        case ShiftKind::RotateLeft: a_.rcl(v, imm(1)); break;
                        case ShiftKind::RotateRight: a_.rcr(v, imm(1)); break;
                    }
                });
            case NodeKind::Multiply: {
                const Gp r = own(n.a, wanted);
                a_.imul(r, value(n.b));
                used(n.b);
                return r;
            }
            case NodeKind::MultiplySigned: {
                const Gp r = own(n.a, wanted);
                a_.movsx(r, r.r16());
                a_.movsx(eax, value(n.b).r16());
                used(n.b);
                a_.imul(r, eax);
                return r;
            }
            case NodeKind::Chosen: {  // (the flag is a carry, and in its register by now)
                const Gp r = own(n.b, wanted);
                const Gp other = value(n.a);
                a_.test(kCarry, kCarry);
                a_.cmovnz(r, other);
                used(n.a);
                return r;
            }
            case NodeKind::High: return unary([&](const Gp& r) { a_.shr(r, imm(8)); });
            case NodeKind::Low: return unary([&](const Gp& r) { a_.movzx(r, r.r8()); });
            case NodeKind::Joined: {
                const Gp r = own(n.a, wanted);
                a_.shl(r, imm(8));
                a_.or_(r, value(n.b));
                used(n.b);
                return r;
            }
            case NodeKind::Extended:
                return unary([&](const Gp& r) {
                    a_.movsx(r, r.r8());
                    a_.movzx(r, r.r16());
                });
            case NodeKind::HighWord: return unary([&](const Gp& r) { a_.shr(r, imm(16)); });
            case NodeKind::LowWord: return unary([&](const Gp& r) { a_.movzx(r, r.r16()); });
            case NodeKind::Constant: case NodeKind::Register: case NodeKind::Load: break;
        }
        throw sim::jit::JitError("hcs12 jit: a value that should be there");
    }

    // The flags that come of a sum go to their registers here, from the host's.
    Gp arithmetic(NodeId id, std::optional<Gp> wanted) {
        const Node& n = node(id);
        const Gp r = own(n.a, wanted);
        const Gp v = sized(r, n.size);
        const bool adds = n.kind == NodeKind::Add;
        if (node(n.b).kind != NodeKind::Constant && !(node(n.b).kind == NodeKind::Register && node(n.b).reg == Reg::B)) {
            at_[size_t(n.b)] = value(n.b);  // (before the carry is in the host's flag)
        }
        if (n.flag != kNoNode) {
            a_.bt(kCarry, imm(0));
        }
        const auto apply = [&](const auto& by) {
            if (n.flag != kNoNode) {
                adds ? a_.adc(v, by) : a_.sbb(v, by);
            } else {
                adds ? a_.add(v, by) : a_.sub(v, by);
            }
        };
        with_operand(n.b, n.size, apply, [&](int32_t by) { apply(imm(by)); });
        const auto is_of = [&](uint8_t mask, FlagId f, FlagKind kind) {
            return (e_->flags_set & live_ & mask) != 0 && flag(f).kind == kind && flag(f).node == id;
        };
        if (is_of(ccr::kC, e_->status.c, FlagKind::Carry)) {
            a_.setc(kCarry.r8());
        }
        if (is_of(ccr::kV, e_->status.v, FlagKind::Overflow)) {
            a_.seto(kOverflow.r8());
        }
        if (is_of(ccr::kH, e_->status.h, FlagKind::Half)) {
            a_.lahf();
            a_.mov(al, ah);  // (AH has no encoding beside R15)
            a_.mov(byte_ptr(kMemory, kHalfCarry), al);
        }
        return r;
    }

    // ---- memory
    struct Place {
        std::optional<Gp> base;
        int32_t offset = 0;
    };
    // A sum past either end of the 64 KB has a tag of its own (FlatMemory), so it need not wrap here.
    Place place(NodeId at) {
        const auto displacement = [](uint32_t by) { return by >= 0x10000 - FlatMemory::kBelow ? int32_t(by) - 0x10000 : int32_t(by); };
        const Node& n = node(at);
        if (n.kind == NodeKind::Constant) {
            return {std::nullopt, int32_t(n.number)};
        }
        if (n.kind == NodeKind::Step && !at_[size_t(at)]) {
            return {value(n.a), displacement(n.number)};
        }
        return {value(at), 0};
    }
    static Mem memory_at(const Place& p, int32_t more, unsigned size) {
        return p.base ? ptr(kMemory, p.base->r64(), 0, p.offset + more, size) : ptr(kMemory, p.offset + more, size);
    }
    void look(const Place& p, unsigned size, bool writes) {
        if (!p.base || !looks_) {
            return;
        }
        const Mem tag = memory_at(p, int32_t(FlatMemory::tags_offset()), size);
        if (writes) {
            a_.cmp(tag, imm(0));
            a_.jne(slow_);
        } else if (size == 1) {
            a_.cmp(tag, imm(uint8_t(Region::Flash)));
            a_.ja(slow_);
        } else {
            a_.test(tag, imm(0xFEFE));
            a_.jnz(slow_);
        }
        slow_used_ = true;
    }
    void memory_accesses() {
        store_place_ = {};
        bool looked = false;
        for (const NodeId id : e_->loads) {
            const Node& n = node(id);
            const Place p = place(n.a);
            const bool same = n.a == e_->store_at;
            look(p, n.size, same);
            looked = looked || same;
            const Gp to = take();
            if (!p.base && !is_plain(*e_, n.a, n.size, Region::Flash)) {
                access({.address = uint16_t(p.offset), .size = n.size, .write = false});
                a_.mov(to, eax);
            } else if (n.size == 1) {
                a_.movzx(to, memory_at(p, 0, 1));
            } else {
                a_.movzx(to, memory_at(p, 0, 2));
                a_.rol(to.r16(), imm(8));
            }
            at_[size_t(id)] = to;
            if (same) {
                store_place_ = p;
            } else {
                gave_back_address(n.a);
            }
        }
        if (e_->store_at != kNoNode && !looked) {
            store_place_ = place(e_->store_at);
            look(store_place_, e_->store_size, true);
        }
    }
    // What is read is in eax; what is to be written was passed already.
    void access(AccessInfo info) {
        info.next = step_info_.insn.next;
        info.after = step_info_.after;
        cache_.accesses_.push_back(info);
        a_.mov(rax, imm(number(&cache_.accesses_.back())));
        a_.call(imm(number(cache_.access_)));
    }
    // An address made in a register is free again once it has been used.
    void gave_back_address(NodeId at) {
        if (node(at).kind != NodeKind::Constant && at_[size_t(at)]) {
            used(at);
        } else if (uses_[size_t(at)] > 0) {
            uses_[size_t(at)]--;
        }
    }

    void store() {
        if (e_->store_at == kNoNode) {
            return;
        }
        const Node& n = node(e_->store_value);
        if (!store_place_.base && !is_plain(*e_, e_->store_at, e_->store_size, Region::Ram)) {
            if (n.kind == NodeKind::Constant) {
                a_.mov(word_ptr(kMemory, kPassed), imm(n.number));
            } else {
                a_.mov(eax, value(e_->store_value));
                a_.mov(word_ptr(kMemory, kPassed), ax);
            }
            access({.address = uint16_t(store_place_.offset), .size = e_->store_size, .write = true});
            return;
        }
        const Mem to = memory_at(store_place_, 0, e_->store_size);
        if (n.kind == NodeKind::Constant) {
            const uint32_t v = n.number;
            a_.mov(to, imm(e_->store_size == 1 ? v : ((v & 0xFF) << 8) | (v >> 8)));
            return;
        }
        if (e_->store_size == 1) {
            if (n.kind == NodeKind::Register && n.reg == Reg::B) {
                a_.mov(to, bl);
            } else {
                a_.mov(to, value(e_->store_value).r8());
            }
            return;
        }
        a_.mov(eax, value(e_->store_value));
        a_.rol(ax, imm(8));
        a_.mov(to, ax);
    }

    // ---- everything behind the last look
    void values(const PlannedInsn& p) {
        const uint8_t set = e_->flags_set & live_;
        const bool ends = e_->condition != kNoNode || e_->jump != kNoNode;

        // The value that Z is of goes where Z is, and may as well stay there.
        const auto shown = [&](FlagId id) { return id == kNoNode ? kNoNode : flag(id).kind == FlagKind::Zero ? flag(id).node : kNoNode; };
        const NodeId z = (set & ccr::kZ) != 0 ? shown(e_->status.z) : kNoNode;

        // registers first: what is made of the old ones and not of the flags
        struct Commit {
            Reg reg;
            NodeId id;
            bool in_place = false;  // a step of itself
        };
        std::array<Commit, 6> commits;
        size_t count = 0;
        for (const auto& [reg, id] : {std::pair{Reg::D, e_->d}, std::pair{Reg::A, e_->a}, std::pair{Reg::B, e_->b}, std::pair{Reg::X, e_->x},
                                      std::pair{Reg::Y, e_->y}, std::pair{Reg::Sp, e_->sp}}) {
            if (id != kNoNode) {
                const Node& n = node(id);
                const bool own_step = n.kind == NodeKind::Step && n.size == 2 && id != z && !at_[size_t(id)] && uses_[size_t(id)] == 1 &&
                                      node(n.a).kind == NodeKind::Register && node(n.a).reg == reg;
                commits[count++] = {reg, id, own_step};
            }
        }

        if (z != kNoNode && !at_[size_t(z)] && node(z).kind != NodeKind::Register && node(z).kind != NodeKind::Constant) {
            // Z's register may be wanted as it was by what is made here: only a branch looks at it, and it has no value
            at_[size_t(z)] = into(z, kZero);
        }
        for (const auto& [mask, id] : {std::pair{ccr::kC, e_->status.c}, std::pair{ccr::kV, e_->status.v}, std::pair{ccr::kH, e_->status.h}}) {
            // (these are made with the sum, wherever that goes)
            if ((set & mask) != 0 && (flag(id).kind == FlagKind::Carry || flag(id).kind == FlagKind::Overflow || flag(id).kind == FlagKind::Half)) {
                value(flag(id).node);
            }
        }
        if (e_->store_at != kNoNode && !is_simple(e_->store_value)) {
            value(e_->store_value);
        }
        for (size_t k = 0; k < count; k++) {
            if (!commits[k].in_place) {
                const Node& n = node(commits[k].id);
                const bool taken_over = n.kind == NodeKind::Register && count > 1;
                if (taken_over && !at_[size_t(commits[k].id)]) {
                    const Gp r = take();
                    copy_leaf(r, n.reg);
                    at_[size_t(commits[k].id)] = r;
                } else if (n.kind != NodeKind::Constant) {
                    value(commits[k].id);
                }
            }
        }
        std::optional<Gp> to;
        if (e_->jump != kNoNode && node(e_->jump).kind != NodeKind::Constant) {
            to = value(e_->jump);
            if (home_is_written(*to)) {
                const Gp r = take();
                a_.mov(r, *to);
                to = r;
            }
        }
        std::optional<Gp> tested;  // a condition on a value the instruction makes
        if (e_->condition != kNoNode && flag(e_->condition).kind == FlagKind::Zero) {
            tested = value(flag(e_->condition).node);
        }

        set_flags(set, z);
        store();

        for (size_t k = 0; k < count; k++) {
            if (!commits[k].in_place) {
                write(commits[k].reg, commits[k].id);
            }
        }
        for (size_t k = 0; k < count; k++) {
            if (commits[k].in_place) {
                const Gp r = *home(commits[k].reg);
                a_.lea(r, dword_ptr(r.r64(), int16_t(node(commits[k].id).number)));
                a_.movzx(r, r.r16());
            }
        }

        if (!ends) {
            return;
        }
        if (e_->jump != kNoNode) {
            if (to) {
                a_.mov(eax, *to);
                go();
            } else {
                follow({uint16_t(node(e_->jump).number), 0});
            }
            return;
        }
        if (tested) {
            const unsigned size = flag(e_->condition).size;
            a_.test(sized(*tested, size), sized(*tested, size));
            branch(p, e_->when ? CondCode::kZ : CondCode::kNZ);
        } else {
            emit_branch(p);
        }
    }
    bool is_simple(NodeId id) const {
        const NodeKind k = node(id).kind;
        return k == NodeKind::Constant || (k == NodeKind::Register && (node(id).reg != Reg::A));
    }
    bool home_is_written(const Gp& r) const {
        return (r.id() == kX.id() && e_->x != kNoNode) || (r.id() == kY.id() && e_->y != kNoNode) || (r.id() == kSp.id() && e_->sp != kNoNode) ||
               (r.id() == kD.id() && (e_->d != kNoNode || e_->a != kNoNode || e_->b != kNoNode));
    }
    void write(Reg reg, NodeId id) {
        const Node& n = node(id);
        if (reg == Reg::A) {
            if (n.kind == NodeKind::Constant) {
                a_.mov(bh, imm(n.number));
            } else {
                a_.mov(eax, value(id));
                a_.mov(bh, al);
            }
        } else if (reg == Reg::B) {
            if (n.kind == NodeKind::Constant) {
                a_.mov(bl, imm(n.number));
            } else {
                a_.mov(bl, value(id).r8());
            }
        } else if (n.kind == NodeKind::Constant) {
            a_.mov(*home(reg), imm(n.number));
        } else if (const Gp from = value(id); from.id() != home(reg)->id()) {
            a_.mov(*home(reg), from);
        }
    }

    void set_flags(uint8_t set, NodeId z) {
        const Status<FlagId>& s = e_->status;
        if ((set & ccr::kH) != 0 && flag(s.h).kind == FlagKind::Known) {
            a_.mov(byte_ptr(kMemory, kHalfCarry), imm(flag(s.h).number != 0 ? 0x10 : 0));
        }
        if ((set & ccr::kV) != 0 && flag(s.v).kind != FlagKind::Overflow) {
            to_bit(kOverflow, s.v);
        }
        if ((set & ccr::kC) != 0 && flag(s.c).kind != FlagKind::Carry) {
            to_bit(kCarry, s.c);
        }
        if ((set & ccr::kN) != 0) {
            const FlagNode& n = flag(s.n);
            if (n.kind == FlagKind::Known) {
                n.number != 0 ? a_.mov(kNegative, imm(-1)) : a_.xor_(kNegative, kNegative);
            } else {
                const Gp v = value(n.node);
                if (n.size == 1) {
                    a_.movsx(kNegative, v.r8());
                } else if (n.size == 2) {
                    a_.movsx(kNegative, v.r16());
                } else {
                    a_.mov(kNegative, v);
                }
            }
        }
        if ((set & ccr::kZ) != 0) {
            const FlagNode& f = flag(s.z);
            if (f.kind == FlagKind::Known) {
                f.number != 0 ? a_.xor_(kZero, kZero) : a_.mov(kZero, imm(1));
            } else if (const Gp v = value(z); v.id() != kZero.id()) {
                a_.mov(kZero, v);
            }
        }
    }
    // A flag as 0 or 1.
    void to_bit(const Gp& to, FlagId id) {
        const FlagNode& f = flag(id);
        switch (f.kind) {
            case FlagKind::Known: f.number != 0 ? a_.mov(to, imm(1)) : a_.xor_(to, to); return;
            case FlagKind::Sign: case FlagKind::Bit: {
                const unsigned n = f.kind == FlagKind::Sign ? 8u * f.size - 1 : f.number;
                a_.mov(to, value(f.node));
                if (n != 0) {
                    a_.shr(to, imm(n));
                }
                if (f.kind == FlagKind::Bit) {
                    a_.and_(to, imm(1));
                }
                return;
            }
            case FlagKind::Differ:
                to_bit(to, f.f);
                to_bit(eax, f.g);
                a_.xor_(to, eax);
                return;
            case FlagKind::Status: case FlagKind::Zero: case FlagKind::Carry: case FlagKind::Half: case FlagKind::Overflow:
            case FlagKind::Either:
                break;
        }
        throw sim::jit::JitError("hcs12 jit: a flag of a kind no instruction leaves");
    }

    // ---- branches
    bool compares(const PlannedInsn& p) const {
        return p.effects && !p.direct && !always_steps_.contains(p.pc) && (p.in->op == Op::Cmp || p.in->op == Op::Sub);
    }
    static bool follows_compare(const PlannedInsn& p) {
        return p.effects && p.effects->condition != kNoNode && p.effects->loads.empty() && p.effects->flags_used != 0;
    }
    void branch(const PlannedInsn& p, CondCode taken) {
        const Label away = a_.new_label();
        a_.j(taken, away);
        cold_.push_back([this, away, edge = Edge{p.in->target, p.in->taken}] {
            a_.bind(away);
            follow(edge);
        });
        follow({p.in->next, 0});
    }
    // One that looks at the flags alone.
    void emit_branch(const PlannedInsn& p) {
        const Effects& e = *p.effects;
        if (is_always(e)) {
            follow({p.in->target, p.in->taken});
            return;
        }
        if (never(e)) {
            follow({p.in->next, 0});
            return;
        }
        const auto cc = [&](CondCode set, CondCode clear) { return e.when ? set : clear; };
        const auto f_of = [&](FlagId id) -> const FlagNode& { return e.flags[size_t(id)]; };
        const FlagNode& f = f_of(e.condition);
        const bool compared = std::exchange(compared_, false);
        if (f.kind == FlagKind::Status) {
            if (compared) {
                branch(p, f.number == ccr::kC   ? cc(CondCode::kC, CondCode::kNC)
                          : f.number == ccr::kZ ? cc(CondCode::kZ, CondCode::kNZ)
                          : f.number == ccr::kN ? cc(CondCode::kS, CondCode::kNS)
                                                : cc(CondCode::kO, CondCode::kNO));
            } else if (f.number == ccr::kZ) {
                a_.test(kZero, kZero);
                branch(p, cc(CondCode::kZ, CondCode::kNZ));
            } else if (f.number == ccr::kN) {
                a_.test(kNegative, kNegative);
                branch(p, cc(CondCode::kS, CondCode::kNS));
            } else {
                const Gp& r = f.number == ccr::kC ? kCarry : kOverflow;
                a_.test(r, r);
                branch(p, cc(CondCode::kNZ, CondCode::kZ));
            }
            return;
        }
        // C or Z; N xor V; (N xor V) or Z
        const bool is_signed = f.kind == FlagKind::Differ || f_of(f.f).kind == FlagKind::Differ;
        const bool or_equal = f.kind == FlagKind::Either;
        if (compared) {
            branch(p, !is_signed ? cc(CondCode::kBE, CondCode::kA) : or_equal ? cc(CondCode::kLE, CondCode::kG) : cc(CondCode::kL, CondCode::kGE));
            return;
        }
        if (is_signed) {
            a_.mov(eax, kNegative);
            a_.shr(eax, imm(31));
            a_.xor_(eax, kOverflow);
        } else {
            a_.mov(eax, kCarry);
        }
        if (or_equal) {
            a_.cmp(kZero, imm(1));  // (borrows when Z is set)
            a_.adc(eax, imm(0));
        }
        branch(p, cc(CondCode::kNZ, CondCode::kZ));
    }

    JitCache& cache_;
    const FlatMemory& memory_;
    const Decode& decode_;
    Thrower thrower_;
    asmjit::CodeHolder code_;
    Assembler a_;

    std::map<uint16_t, PlannedBlock> blocks_;  // (which stay where they are)
    std::map<uint16_t, Label> gates_;
    std::vector<std::pair<uint16_t, Label>> resumes_;
    std::vector<uint16_t> order_;
    std::set<uint16_t> always_steps_;
    std::deque<std::function<void()>> cold_;
    int next_block_ = -1;

    // of the instruction that is being written
    const Effects* e_ = nullptr;
    uint8_t live_ = 0;
    bool looks_ = true;  // at the tags: the guard has not
    std::vector<std::optional<Gp>> at_;  // by node
    std::vector<int> uses_;              // by node, those to come
    unsigned free_ = 0;                  // of kScratch
    Label slow_;
    bool slow_used_ = false;
    Place store_place_;
    StepInfo step_info_;
    bool compared_ = false;  // the host's flags are those of the comparison before
};

// ---------------------------------------------------------------------------------------------- what every block shares

namespace {

// `state` in rcx.
void store_state(Assembler& a) {
    a.mov(word_ptr(rcx, offsetof(CpuState, d)), kD.r16());
    a.mov(word_ptr(rcx, offsetof(CpuState, x)), kX.r16());
    a.mov(word_ptr(rcx, offsetof(CpuState, y)), kY.r16());
    a.mov(word_ptr(rcx, offsetof(CpuState, sp)), kSp.r16());
    a.xor_(eax, eax);
    a.test(kZero, kZero);
    a.setz(al);
    a.shr(kNegative, imm(31));
    a.lea(eax, dword_ptr(rax, rdi, 1));  // N:Z
    a.lea(eax, dword_ptr(r8, rax, 1));   // V
    a.lea(eax, dword_ptr(r9, rax, 1));   // C
    a.movzx(edx, byte_ptr(kMemory, kHalfCarry));
    a.and_(edx, imm(0x10));
    a.lea(eax, dword_ptr(rax, rdx, 1));
    a.and_(byte_ptr(rcx, offsetof(CpuState, ccr)), imm(ccr::kS | ccr::kX | ccr::kI));
    a.or_(byte_ptr(rcx, offsetof(CpuState, ccr)), al);
}
void load_state(Assembler& a) {
    a.movzx(kD, word_ptr(rcx, offsetof(CpuState, d)));
    a.movzx(kX, word_ptr(rcx, offsetof(CpuState, x)));
    a.movzx(kY, word_ptr(rcx, offsetof(CpuState, y)));
    a.movzx(kSp, word_ptr(rcx, offsetof(CpuState, sp)));
    a.movzx(edx, byte_ptr(rcx, offsetof(CpuState, ccr)));
    load_flags(a);
}
void restore_and_return(Assembler& a) {
    a.add(rsp, imm(24));
    a.pop(r15);
    a.pop(r14);
    a.pop(r13);
    a.pop(r12);
    a.pop(rbp);
    a.pop(rbx);
    a.ret();
}

}  // namespace

void JitCache::emit_runtime() {
    Thrower thrower;
    asmjit::CodeHolder code;
    code.set_error_handler(&thrower);
    check(code.init(asmjit::Environment::host()), "init");
    Assembler a(&code);

    // enter(context, gate). The context is at [rsp] while blocks run.
    const Label enter = a.new_label();
    a.bind(enter);
    a.push(rbx);
    a.push(rbp);
    a.push(r12);
    a.push(r13);
    a.push(r14);
    a.push(r15);
    a.sub(rsp, imm(24));
    a.mov(qword_ptr(rsp), rdi);
    a.mov(rax, rsi);
    a.mov(kMemory, qword_ptr(rdi, offsetof(Context, memory)));
    a.mov(kBudget, qword_ptr(rdi, offsetof(Context, limit)));
    a.mov(rcx, qword_ptr(rdi, offsetof(Context, state)));
    a.sub(kBudget, qword_ptr(rcx, offsetof(CpuState, cycles)));
    load_state(a);
    a.jmp(rax);

    // eax: the pc
    a.align(asmjit::AlignMode::kCode, 16);
    const Label leave = a.new_label();
    a.bind(leave);
    a.mov(r10, qword_ptr(rsp));
    a.mov(rcx, qword_ptr(r10, offsetof(Context, state)));
    a.mov(word_ptr(rcx, offsetof(CpuState, pc)), ax);
    store_state(a);
    a.mov(rax, qword_ptr(r10, offsetof(Context, limit)));
    a.sub(rax, kBudget);
    a.mov(qword_ptr(rcx, offsetof(CpuState, cycles)), rax);
    restore_and_return(a);

    // r10: the StepInfo. Leaves rcx: the state.
    const auto step = [&a](int32_t context) {
        a.mov(r11, qword_ptr(rsp, context));
        a.mov(rcx, qword_ptr(r11, offsetof(Context, state)));
        store_state(a);
        a.mov(qword_ptr(r11, offsetof(Context, budget)), kBudget);
        a.mov(rdi, r11);
        a.mov(rsi, r10);
        a.call(qword_ptr(r11, offsetof(Context, step)));
        a.mov(r11, qword_ptr(rsp, context));
        a.mov(rcx, qword_ptr(r11, offsetof(Context, state)));
        a.mov(kBudget, qword_ptr(r11, offsetof(Context, budget)));
    };
    a.align(asmjit::AlignMode::kCode, 16);
    const Label step_back = a.new_label();
    const Label over = a.new_label();
    a.bind(step_back);
    a.sub(rsp, imm(8));
    step(16);
    a.add(rsp, imm(8));
    a.test(eax, eax);
    a.jz(over);
    load_state(a);
    a.ret();
    a.bind(over);
    a.add(rsp, imm(8));
    restore_and_return(a);

    a.align(asmjit::AlignMode::kCode, 16);
    const Label step_and_go = a.new_label();
    const Label out = a.new_label();
    a.bind(step_and_go);
    step(0);
    a.test(eax, eax);
    a.jz(out);
    load_state(a);
    a.movzx(eax, word_ptr(rcx, offsetof(CpuState, pc)));
    a.mov(r11, imm(number(table_.data())));
    a.jmp(qword_ptr(r11, rax, 3));
    a.bind(out);
    restore_and_return(a);

    // rax: the AccessInfo. (The blocks' stack is aligned; the call and eight registers leave it 8 off.)
    a.align(asmjit::AlignMode::kCode, 16);
    const Label access = a.new_label();
    const std::array<Gp, 8> kept{rcx, rdx, rsi, rdi, r8, r9, r10, r11};
    a.bind(access);
    for (const Gp& r : kept) {
        a.push(r);
    }
    a.sub(rsp, imm(8));
    a.mov(rdi, qword_ptr(rsp, 80));
    a.mov(rsi, rax);
    a.mov(qword_ptr(rdi, offsetof(Context, budget)), kBudget);
    a.call(qword_ptr(rdi, offsetof(Context, access)));
    a.mov(rdi, qword_ptr(rsp, 80));
    a.mov(kBudget, qword_ptr(rdi, offsetof(Context, budget)));
    a.add(rsp, imm(8));
    for (size_t k = kept.size(); k-- > 0;) {
        a.pop(kept[k]);
    }
    a.ret();

    const std::byte* const at = install(memory_, code);
    if (at == nullptr) {
        throw sim::jit::JitError("hcs12 jit: no room for the entry code");
    }
    const auto where = [&](const Label& label) { return at + code.label_offset_from_base(label); };
    enter_ = reinterpret_cast<void (*)(Context*, const void*)>(number(where(enter)));
    leave_ = where(leave);
    step_ = where(step_back);
    step_and_go_ = where(step_and_go);
    access_ = where(access);
}

JitCache::JitCache(DecodeCache& decoded, size_t code_bytes) : decoded_(decoded), memory_(code_bytes), blocks_(65536), table_(65536), resume_(65536) {
    decoded_.on_clear = [this] { drop(); };
    emit_runtime();
    std::ranges::fill(table_, leave_);
    std::ranges::fill(resume_, leave_);
}

JitCache::~JitCache() {
    decoded_.on_clear = nullptr;
}

void JitCache::reset() {
    stats.resets++;
    stale_ = false;
    memory_.reset();
    steps_.clear();
    accesses_.clear();
    std::ranges::fill(blocks_, Block{});
    emit_runtime();
    std::ranges::fill(table_, leave_);
    std::ranges::fill(resume_, leave_);
}

void JitCache::translate(uint16_t pc, const FlatMemory& memory, const std::function<const Insn&(uint16_t)>& decode) {
    if (Translator(*this, memory, decode).translate(pc)) {
        return;
    }
    SPDLOG_DEBUG("hcs12 jit: the code memory is full, every block dropped");
    reset();
    Translator(*this, memory, decode).translate(pc);
}

}  // namespace sim::hcs12::jit

#else

#include "hcs12/jit/jit_engine.h"

namespace sim::hcs12::jit {

bool host_supported() {
    return false;
}
JitCache::JitCache(DecodeCache& decoded, size_t code_bytes) : decoded_(decoded), memory_(code_bytes) {
}
JitCache::~JitCache() = default;
void JitCache::reset() {
}
void JitCache::translate(uint16_t, const FlatMemory&, const std::function<const Insn&(uint16_t)>&) {
}

}  // namespace sim::hcs12::jit

#endif
