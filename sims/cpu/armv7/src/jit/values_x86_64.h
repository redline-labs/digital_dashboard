// The nodes of an Effect (expressions.h) in the registers of an x86-64 host, for translator_x86_64.cpp.
//
// A node is worked out when something asks for it, into one of the four temporaries, and what it is made of is free
// again after its last use: begin(), want() for each node that will be asked for, count(), and then value() or test()
// and done() in turn. A guest register is read where it lives until it is written, so whoever writes one asks first
// whether anything still needs it as it was (needs()). When four are not enough, one waits in the red zone.
#pragma once

#include <asmjit/x86.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <utility>

#include "armv7/cpu_state.h"
#include "armv7/jit.h"
#include "common/jit/jit_error.h"
#include "jit/expressions.h"

namespace sim::armv7::jit::x86_64 {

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

inline const Gp* host_of(unsigned guest) {
    for (const HostRegister& h : kHostRegisters) {
        if (h.guest == guest) {
            return &h.host;
        }
    }
    return nullptr;
}

constexpr int32_t kStateR = int32_t(offsetof(CpuState, r));
constexpr int32_t kStateCpsr = int32_t(offsetof(CpuState, cpsr));
constexpr int32_t kStateD = int32_t(offsetof(CpuState, d));
constexpr int32_t kStateFpscr = int32_t(offsetof(CpuState, fpscr));

// Context::flags: byte 0 is V, byte 1 what LAHF leaves in AH.
constexpr uint32_t kFlagV = 0x0001;
constexpr uint32_t kFlagNotC = 0x0100;
constexpr uint32_t kFlagZ = 0x4000;
constexpr uint32_t kFlagN = 0x8000;

inline Mem reg_mem(unsigned n) { return dword_ptr(kState, kStateR + int32_t(4 * n)); }

class Values {
   public:
    using Kind = Node::Kind;

    Values(Assembler& a, int32_t context) : a_(a), context_(context) {}

    // Where to go when the host's floating point is not ARM's for this one: the instruction has done nothing yet.
    Label slow;
    // The host's flags are not what they were before.
    bool touched = false;

    // ------------------------------------------------------------------------------------------ what is needed

    void begin(const Effect& e) {
        e_ = &e;
        std::fill_n(uses_.begin(), e.count, 0);
        std::fill_n(places_.begin(), e.count, Place{});
        owners_.fill(kFree);
        pins_.fill(0);
        spilled_ = 0;
        vectors_ = 0;
        loads_ = 0;
    }
    void want(uint8_t n) {
        if (n != Node::kNone) {
            uses_[n]++;
        }
    }
    void count() {
        for (size_t k = e_->count; k-- > 0;) {
            const Node& n = e_->nodes[k];
            if (uses_[k] != 0) {
                want(n.a);
                want(n.b);
                want(n.c);
                loads_ += n.kind == Kind::Loaded ? 1 : 0;
            }
        }
    }
    // The memory of the accesses is at rcx + rax, from the first one's address, until the last that is loaded is used
    // (or free_memory()).
    void memory_is_there() {
        owners_[0] = owners_[1] = kMemory;
        if (loads_ == 0 && !e_->stores) {
            free_memory();
        }
    }
    void free_memory() {
        owners_[0] = owners_[1] = kFree;
    }
    // What was loaded is in eax.
    void loaded_is_there(uint8_t n) {
        loads_ = 0;
        owners_[0] = n;
        places_[n] = {Place::Temporary, 0};
    }
    Mem memory(size_t access, uint32_t bytes) const {
        const int32_t from = int32_t(offset(e_->accesses[access].at) - offset(e_->accesses[0].at));
        return Mem(rcx, rax, 0, from, bytes);
    }
    // What an address is beside the node that it counts from
    uint32_t offset(uint8_t at) const {
        const Node& n = (*e_)[at];
        return n.kind == Kind::Constant                             ? uint32_t(n.number)
               : n.kind == Kind::Add && e_->is_constant(n.b) ? uint32_t((*e_)[n.b].number)
                                                                    : 0;
    }

    // How often something will ask for the state's own node `n` yet, leaving out what is worked out for `but`.
    bool needs(const Node& old, uint8_t but = Node::kNone) const {
        for (size_t k = 0; k < e_->count; k++) {
            if (e_->nodes[k] == old && uses_[k] != 0) {
                return but == Node::kNone || uses_[k] != within(but, uint8_t(k));
            }
        }
        return false;
    }
    // Whether an extension register's bytes will be asked for yet, but for `but`
    bool needs_bytes(unsigned from, unsigned bytes, uint8_t but) const {
        for (size_t k = 0; k < e_->count; k++) {
            const Node& n = e_->nodes[k];
            if (n.kind == Kind::Element && uses_[k] != 0 && n.number < from + bytes && from < n.number + n.bytes &&
                uses_[k] != within(but, uint8_t(k))) {
                return true;
            }
        }
        return false;
    }
    int uses(uint8_t n) const { return uses_[n]; }
    bool is_worked_out(uint8_t n) const { return places_[n].where != Place::Nowhere; }

    // ------------------------------------------------------------------------------------------------- values

    // The node in a register, which stays until done(). Its last step goes straight to `wanted` where it can: a
    // register that nothing else needs any more.
    Gp value(uint8_t n, const Gp* wanted = nullptr) {
        Place& p = places_[n];
        if (p.where == Place::Nowhere) {
            const Node& node = (*e_)[n];
            if (node.kind == Kind::Register) {
                if (const Gp* h = host_of(unsigned(node.number))) {
                    return *h;
                }
            }
            const Gp r = compute(n, wanted);
            const int t = temporary_of(r);
            if (t < 0) {
                return r;  // (`wanted`, which whoever asked knows of)
            }
            owners_[size_t(t)] = n;
            p = {Place::Temporary, t};
        } else if (p.where == Place::RedZone) {
            const int slot = p.index;
            const Gp r = temporary();
            a_.mov(r.r64(), red_zone(slot));
            spilled_ &= ~(1u << slot);
            p = {Place::Temporary, temporary_of(r)};
            owners_[size_t(p.index)] = n;
        } else if (p.where == Place::Guest) {
            return *host_of(unsigned(p.index));
        }
        pins_[size_t(p.index)]++;
        return kTemporaries[size_t(p.index)];
    }
    // One use of it less
    void done(uint8_t n) {
        uses_[n]--;
        const Place p = places_[n];
        if (p.where == Place::Temporary) {
            pins_[size_t(p.index)] = std::max(0, pins_[size_t(p.index)] - 1);
            if (uses_[n] == 0) {
                owners_[size_t(p.index)] = kFree;
                pins_[size_t(p.index)] = 0;
                places_[n] = {};
            }
        }
    }
    // Worked out, and kept until it is asked for again
    void prepare(uint8_t n) {
        value(n);
        if (places_[n].where == Place::Temporary) {
            pins_[size_t(places_[n].index)]--;
        }
    }
    // ...and safe from what is written to a guest register
    void prepare_copy(uint8_t n) {
        const Node& node = (*e_)[n];
        const Gp* h = node.kind == Kind::Register ? host_of(unsigned(node.number)) : nullptr;
        if (h == nullptr || is_worked_out(n)) {
            prepare(n);
            return;
        }
        const Gp r = temporary();
        a_.mov(r, *h);
        const int t = temporary_of(r);
        owners_[size_t(t)] = n;
        places_[n] = {Place::Temporary, t};
    }
    // It is in a guest register's own from now on.
    void is_in_guest(uint8_t n, unsigned guest) {
        if (const Place p = places_[n]; p.where == Place::Temporary) {
            owners_[size_t(p.index)] = kFree;
            pins_[size_t(p.index)] = 0;
        }
        places_[n] = {Place::Guest, int(guest)};
    }
    // Something to read: a constant, a guest register or an extension register where it lives, or a value.
    Operand source(uint8_t n, bool wide = false) {
        const Node& node = (*e_)[n];
        if (places_[n].where == Place::Nowhere) {
            if (node.kind == Kind::Constant && (!wide || fits(node.number))) {
                return imm(wide ? int64_t(node.number) : int64_t(int32_t(uint32_t(node.number))));
            }
            if (const auto m = in_state(n); m && node.bytes == (wide ? 8 : 4)) {
                return *m;
            }
        }
        const Gp r = value(n);
        return wide ? r.r64() : r;
    }
    // A temporary for whoever asks, until give_back().
    Gp temporary() {
        for (size_t k = 0; k < owners_.size(); k++) {
            if (owners_[k] == kFree) {
                owners_[k] = kTaken;
                return kTemporaries[k];
            }
        }
        for (size_t k = 0; k < owners_.size(); k++) {
            if (owners_[k] < kFree && pins_[k] == 0) {
                move_away(k);
                owners_[k] = kTaken;
                return kTemporaries[k];
            }
        }
        throw sim::jit::JitError("armv7 jit: an instruction needs more registers than there are");
    }
    void give_back(const Gp& r) {
        if (const int t = temporary_of(r); t >= 0 && owners_[size_t(t)] == kTaken) {
            owners_[size_t(t)] = kFree;
        }
    }
    // The sum or difference `n` with the host's flags left as its own.
    Gp with_flags(uint8_t n, const Gp* wanted) {
        const Node& node = (*e_)[n];
        const bool adds = node.kind == Kind::Add || node.kind == Kind::AddWithCarry;
        const bool carries = node.kind == Kind::AddWithCarry || node.kind == Kind::SubtractWithCarry;
        const asmjit::InstId id = carries ? (adds ? Inst::kIdAdc : Inst::kIdSbb) : (adds ? Inst::kIdAdd : Inst::kIdSub);
        if (!carries) {
            return two(id, node, adds, wanted);
        }
        const bool old = (*e_)[node.c].kind == Kind::OldFlag && (*e_)[node.c].number == Node::kC;
        if (!old) {
            prepare(node.c);
        }
        const Gp r = two(id, node, adds, wanted, [&] {
            if (old) {
                a_.bt(flags_mem(), imm(8));
            } else {
                a_.bt(value(node.c), imm(0));
            }
            if (old == adds) {  // (there it is inverted, and SBB takes it so)
                a_.cmc();
            }
        });
        done(node.c);
        return r;
    }

    // The host's sign and zero flags of the value `n`, which is used up. Its carry and its overflow are 0 then.
    void test_sign(uint8_t n) {
        const Node& node = (*e_)[n];
        touched = true;
        if (node.kind == Kind::And && node.bytes == 4 && uses_[n] == 1 && !is_worked_out(n)) {  // TST
            Operand x = source(node.a);
            const Operand y = source(node.b);
            if (x.is_mem() && y.is_mem()) {
                x = value(node.a);
            }
            if (y.is_mem()) a_.emit(Inst::kIdTest, y, x); else a_.emit(Inst::kIdTest, x, y);
            done(node.a);
            done(node.b);
            uses_[n]--;
            return;
        }
        const Gp r = value(n);
        if (node.bytes == 8) a_.test(r.r64(), r.r64()); else a_.test(r, r);
        done(n);
    }
    // Nobody will ask for it, nor for what it is made of on its account.
    void drop(uint8_t n) {
        if (--uses_[n] == 0 && !is_worked_out(n)) {
            for (const uint8_t of : {(*e_)[n].a, (*e_)[n].b, (*e_)[n].c}) {
                if (of != Node::kNone) {
                    drop(of);
                }
            }
        }
    }

    // The same of something loaded, which whoever calls has moved.
    void drop_loaded(uint8_t n) {
        uses_[n]--;
        if (--loads_ == 0) {
            free_memory();
        }
    }

    // ------------------------------------------------------------------------------------------------- flags

    // The host's condition that holds if the flag `n` is set, its flags just made. (done() is still to be called.)
    CondCode test(uint8_t n) {
        const Node& node = (*e_)[n];
        if (is_worked_out(n) || uses_[n] > 1) {
            return test_value(n);
        }
        touched = true;
        const auto compared = [&](CondCode c) {
            Operand x = source(node.a);
            const Operand y = source(node.b);
            if (x.is_imm() || (x.is_mem() && y.is_mem())) {
                x = value(node.a);
            }
            a_.emit(Inst::kIdCmp, x, y);
            done(node.a);
            done(node.b);
            return c;
        };
        switch (node.kind) {
            case Kind::OldFlag: {
                const auto name = Node::FlagName(node.number);
                if (name >= Node::kGe0) {
                    a_.test(dword_ptr(kState, kStateCpsr), imm(int32_t(1u << (16 + name - Node::kGe0))));
                    return CondCode::kNZ;
                }
                if (name == Node::kV) {
                    a_.test(byte_ptr(kState, context_ + kCtxFlags), imm(kFlagV));
                    return CondCode::kNZ;
                }
                a_.test(flags_ah(), imm((name == Node::kN ? kFlagN : name == Node::kZ ? kFlagZ : kFlagNotC) >> 8));
                return name == Node::kC ? CondCode::kZ : CondCode::kNZ;
            }
            case Kind::Flip: {
                const CondCode c = test(node.a);
                done(node.a);
                return negate_cond(c);
            }
            case Kind::Zero: {
                const Operand x = source(node.a);
                if (x.is_reg()) {
                    a_.emit(Inst::kIdTest, x, x);
                } else {
                    a_.emit(Inst::kIdCmp, x, imm(0));
                }
                done(node.a);
                return CondCode::kZ;
            }
            case Kind::Bit: {
                a_.emit(Inst::kIdBt, source(node.a), imm(node.number));
                done(node.a);
                return CondCode::kC;
            }
            case Kind::Equal: return compared(CondCode::kE);
            case Kind::Less: return compared(CondCode::kB);
            case Kind::SignedLess: return compared(CondCode::kL);
            case Kind::NoBorrow: return compared(CondCode::kAE);
            case Kind::DifferenceOverflows: return compared(CondCode::kO);
            case Kind::Carried: case Kind::SumOverflows: {
                const Operand y = source(node.b);
                const Gp t = temporary();
                a_.emit(Inst::kIdMov, t, source(node.a));
                a_.emit(Inst::kIdAdd, t, y);
                give_back(t);
                done(node.a);
                done(node.b);
                return node.kind == Kind::Carried ? CondCode::kC : CondCode::kO;
            }
            case Kind::Constant: case Kind::Register: case Kind::Element: case Kind::Fpscr: case Kind::Loaded:
            case Kind::Add: case Kind::Subtract: case Kind::And: case Kind::Or: case Kind::Xor: case Kind::Not:
            case Kind::AddWithCarry: case Kind::SubtractWithCarry: case Kind::Multiply: case Kind::ShiftLeft:
            case Kind::ShiftRight: case Kind::ShiftAlgebraic: case Kind::RotateRight: case Kind::LeadingZeros:
            case Kind::BytesReversed: case Kind::Extended: case Kind::Product: case Kind::SignedProduct:
            case Kind::Widened: case Kind::SignWidened: case Kind::Joined: case Kind::Repeated: case Kind::Part:
            case Kind::Select: case Kind::FloatSum: case Kind::FloatDifference: case Kind::FloatProduct:
            case Kind::FloatQuotient: case Kind::FloatNegative: case Kind::FloatMagnitude: case Kind::FloatRoot:
            case Kind::ToDouble: case Kind::ToSingle: case Kind::FromInteger: case Kind::FromUnsigned:
            case Kind::ToInteger: case Kind::ToUnsigned: case Kind::CarryOf:
                break;
        }
        return test_value(n);
    }

    // ------------------------------------------------------------------------------------------------- floats

    // One that is worked out in the host's floating point
    bool is_float(uint8_t n) const {
        const Node& node = (*e_)[n];
        switch (node.kind) {
            case Kind::FloatSum: case Kind::FloatDifference: case Kind::FloatProduct: case Kind::FloatQuotient:
            case Kind::FloatRoot: case Kind::ToDouble: case Kind::ToSingle: case Kind::FromInteger:
            case Kind::FromUnsigned:
                return true;
            case Kind::FloatNegative: case Kind::FloatMagnitude: return is_float(node.a);
            case Kind::Constant: case Kind::Register: case Kind::Element: case Kind::OldFlag: case Kind::Fpscr:
            case Kind::Loaded: case Kind::Add: case Kind::Subtract: case Kind::And: case Kind::Or: case Kind::Xor:
            case Kind::Not: case Kind::AddWithCarry: case Kind::SubtractWithCarry: case Kind::Multiply:
            case Kind::ShiftLeft: case Kind::ShiftRight: case Kind::ShiftAlgebraic: case Kind::RotateRight:
            case Kind::LeadingZeros: case Kind::BytesReversed: case Kind::Extended: case Kind::Product:
            case Kind::SignedProduct: case Kind::Widened: case Kind::SignWidened: case Kind::Joined:
            case Kind::Repeated: case Kind::Part: case Kind::Select: case Kind::ToInteger: case Kind::ToUnsigned:
            case Kind::Carried: case Kind::NoBorrow: case Kind::SumOverflows: case Kind::DifferenceOverflows:
            case Kind::CarryOf: case Kind::Zero: case Kind::Equal: case Kind::Less: case Kind::SignedLess:
            case Kind::Bit: case Kind::Flip:
                break;
        }
        return false;
    }

    // The float in a vector register of its own; it is used up.
    Vec vector(uint8_t n) {
        const Node& node = (*e_)[n];
        const bool dbl = node.bytes == 8;
        const auto unary = [&](asmjit::InstId id) {
            const Operand from = float_source(node.a);
            const Vec r = new_vector();
            a_.emit(id, r, from);
            return r;
        };
        const auto binary = [&](asmjit::InstId for_double, asmjit::InstId for_single) {
            const Vec x = vector(node.a);
            a_.emit(dbl ? for_double : for_single, x, float_source(node.b));
            check(x, dbl);
            return x;
        };
        const auto from_integer = [&](bool is_signed) {  // as one of 64 bits, so the unsigned are too
            const Operand from = source(node.a);
            const Gp t = temporary();
            const Vec r = new_vector();
            if (is_signed) a_.emit(Inst::kIdMovsxd, t.r64(), from); else a_.emit(Inst::kIdMov, t, from);
            a_.xorps(r, r);
            if (dbl) a_.cvtsi2sd(r, t.r64()); else a_.cvtsi2ss(r, t.r64());
            give_back(t);
            done(node.a);
            return r;
        };
        if (is_float(n)) {
            uses_[n]--;
        }
        switch (node.kind) {
            case Kind::FloatSum: return binary(Inst::kIdAddsd, Inst::kIdAddss);
            case Kind::FloatDifference: return binary(Inst::kIdSubsd, Inst::kIdSubss);
            case Kind::FloatProduct: return binary(Inst::kIdMulsd, Inst::kIdMulss);
            case Kind::FloatQuotient: return binary(Inst::kIdDivsd, Inst::kIdDivss);
            case Kind::FloatRoot: {
                const Vec r = unary(dbl ? Inst::kIdSqrtsd : Inst::kIdSqrtss);
                check(r, dbl);
                return r;
            }
            case Kind::ToDouble: return unary(Inst::kIdCvtss2sd);
            case Kind::ToSingle: {  // (a NaN's is ARM's)
                const Vec r = unary(Inst::kIdCvtsd2ss);
                const Gp t = temporary();
                a_.movd(t, r);
                a_.add(t, t);
                a_.cmp(t, imm(0x01000000));
                a_.je(slow);
                give_back(t);
                return r;
            }
            case Kind::FromInteger: return from_integer(true);
            case Kind::FromUnsigned: return from_integer(false);
            case Kind::FloatNegative: case Kind::FloatMagnitude:
                if (is_float(node.a)) {
                    const Vec r = vector(node.a);
                    const Gp t = dbl ? temporary().r64() : temporary();
                    if (dbl) a_.movq(t, r); else a_.movd(t, r);
                    set_sign(t, node);
                    if (dbl) a_.movq(r, t); else a_.movd(r, t);
                    give_back(t);
                    return r;
                }
                break;
            case Kind::Constant: case Kind::Register: case Kind::Element: case Kind::OldFlag: case Kind::Fpscr:
            case Kind::Loaded: case Kind::Add: case Kind::Subtract: case Kind::And: case Kind::Or: case Kind::Xor:
            case Kind::Not: case Kind::AddWithCarry: case Kind::SubtractWithCarry: case Kind::Multiply:
            case Kind::ShiftLeft: case Kind::ShiftRight: case Kind::ShiftAlgebraic: case Kind::RotateRight:
            case Kind::LeadingZeros: case Kind::BytesReversed: case Kind::Extended: case Kind::Product:
            case Kind::SignedProduct: case Kind::Widened: case Kind::SignWidened: case Kind::Joined:
            case Kind::Repeated: case Kind::Part: case Kind::Select: case Kind::ToInteger: case Kind::ToUnsigned:
            case Kind::Carried: case Kind::NoBorrow: case Kind::SumOverflows: case Kind::DifferenceOverflows:
            case Kind::CarryOf: case Kind::Zero: case Kind::Equal: case Kind::Less: case Kind::SignedLess:
            case Kind::Bit: case Kind::Flip:
                break;
        }
        const Vec r = new_vector();
        if (node.kind == Kind::Constant && node.number == 0) {
            a_.xorps(r, r);
        } else if (const auto m = in_state(n); m && !is_worked_out(n)) {
            if (dbl) a_.movsd(r, *m); else a_.movss(r, *m);
        } else {
            const Gp v = value(n);
            if (dbl) a_.movq(r, v.r64()); else a_.movd(r, v);
        }
        done(n);
        return r;
    }
    // ...or in the state, for an instruction to read; used up likewise
    Operand float_source(uint8_t n) {
        if (const auto m = in_state(n); m && !is_worked_out(n) && (*e_)[n].kind == Kind::Element) {
            done(n);
            return *m;
        }
        return vector(n);
    }

    Mem flags_mem() const { return dword_ptr(kState, context_ + kCtxFlags); }
    Mem flags_ah() const { return byte_ptr(kState, context_ + kCtxFlags + 1); }

    // The FPSCR |= the flags MXCSR holds (which it keeps: ORing them twice is once).
    void harvest_fp_flags() {
        touched = true;
        const Gp all = temporary(), invalid = temporary();
        const Mem mxcsr = dword_ptr(kState, context_ + kCtxMxcsr);
        a_.stmxcsr(mxcsr);
        a_.mov(all, mxcsr);
        a_.mov(invalid, all);
        a_.and_(invalid, imm(1));
        a_.shr(all, imm(1));
        a_.and_(all, imm(0x1E));
        a_.or_(all, invalid);
        a_.or_(dword_ptr(kState, kStateFpscr), all);
        give_back(all);
        give_back(invalid);
    }

   private:
    struct Place {
        enum Where : uint8_t { Nowhere, Temporary, RedZone, Guest };
        Where where = Nowhere;
        int index = 0;
    };
    static inline const std::array<Gp, 4> kTemporaries{eax, ecx, edx, esi};
    // (below these: the node)
    static constexpr int kFree = 0x100;
    static constexpr int kTaken = 0x101;
    static constexpr int kMemory = 0x102;

    static int temporary_of(const Gp& r) {
        for (size_t k = 0; k < kTemporaries.size(); k++) {
            if (kTemporaries[k].id() == r.id()) {
                return int(k);
            }
        }
        return -1;
    }
    static constexpr bool fits(uint64_t v) { return int64_t(int32_t(uint32_t(v))) == std::bit_cast<int64_t>(v); }
    static Mem red_zone(int slot) { return qword_ptr(rsp, -8 * (slot + 1)); }
    void move_away(size_t k) {
        const int slot = std::countr_one(spilled_);
        if (slot >= 16) {
            throw sim::jit::JitError("armv7 jit: an instruction needs more room than there is");
        }
        spilled_ |= 1u << slot;
        a_.mov(red_zone(slot), kTemporaries[k].r64());
        places_[size_t(owners_[k])] = {Place::RedZone, slot};
    }
    // How often `what` is asked for in working out `n`
    int within(uint8_t n, uint8_t what) const {
        std::array<bool, Effect::kNodes> seen{};
        return within(n, what, seen);
    }
    int within(uint8_t n, uint8_t what, std::array<bool, Effect::kNodes>& seen) const {
        if (n == what) {
            return 1;
        }
        if (seen[n] || is_worked_out(n)) {
            return 0;
        }
        seen[n] = true;
        int out = 0;
        for (const uint8_t of : {(*e_)[n].a, (*e_)[n].b, (*e_)[n].c}) {
            out += of == Node::kNone ? 0 : within(of, what, seen);
        }
        return out;
    }

    // Where the CpuState has what a node is, if it does
    std::optional<Mem> in_state(uint8_t n) const {
        const Node& node = (*e_)[n];
        if (node.kind == Kind::Register && host_of(unsigned(node.number)) == nullptr) {
            return reg_mem(unsigned(node.number));
        }
        if (node.kind == Kind::Element) {
            return Mem(kState, kStateD + int32_t(node.number), node.bytes);
        }
        return std::nullopt;
    }
    // The first `bytes` of a node that is in memory or a register
    Operand narrow(const Operand& o, unsigned bytes) const {
        if (o.is_mem()) {
            Mem m = o.as<Mem>();
            m.set_size(bytes);
            return m;
        }
        return bytes == 1 ? Operand(o.as<Gp>().r8()) : Operand(o.as<Gp>().r16());
    }
    CondCode test_value(uint8_t n) {
        touched = true;
        const Gp r = value(n);
        a_.test(r, r);
        return CondCode::kNZ;
    }
    bool is_last_in_temporary(uint8_t n) const {
        return places_[n].where == Place::Temporary && uses_[n] == 1;
    }
    // Where to work out what is made of `a` (and of nothing that is in `other`): in its own place, in `wanted`, or in a
    // temporary.
    Gp target(uint8_t a, const Gp* wanted, const Operand& other = {}) {
        if (is_last_in_temporary(a)) {
            return kTemporaries[size_t(places_[a].index)];
        }
        return wanted != nullptr && !is(other, *wanted) ? *wanted : temporary();
    }
    static bool is(const Operand& o, const Gp& r) { return o.is_reg() && o.as<Gp>().id() == r.id(); }
    void move(const Gp& d, const Operand& from) {
        if (!is(from, d)) {
            a_.emit(Inst::kIdMov, d, from);
        }
    }

    // d = a op b
    template <class Before>
    Gp two(asmjit::InstId id, const Node& n, bool commutes, const Gp* wanted, Before&& before) {
        const bool wide = n.bytes == 8;
        uint8_t a = n.a, b = n.b;
        if (!e_->is_constant(b)) {  // (what has to be worked out, before an operand is held)
            prepare_if_work(a);
            prepare_if_work(b);
        }
        Operand x = source(a, wide);
        Operand y = source(b, wide);
        if (commutes && !y.is_imm() &&
            ((!is_last_in_temporary(a) && is_last_in_temporary(b)) || (wanted != nullptr && is(y, *wanted)))) {
            std::swap(a, b);
            std::swap(x, y);
        }
        const Gp to = target(a, wanted, a == b ? Operand() : y);
        const Gp d = wide ? to.r64() : to;
        move(d, x);
        before();
        a_.emit(id, d, a == b ? Operand(d) : y);
        touched = true;
        done(a);
        done(b);
        return to;
    }
    Gp two(asmjit::InstId id, const Node& n, bool commutes, const Gp* wanted) {
        return two(id, n, commutes, wanted, [] {});
    }
    void prepare_if_work(uint8_t n) {
        const Kind k = (*e_)[n].kind;
        if (k != Kind::Constant && k != Kind::Register && k != Kind::Element && !is_worked_out(n)) {
            prepare(n);
        }
    }
    // d = op a, in place
    template <class Do>
    Gp one(const Node& n, const Gp* wanted, Do&& emit) {
        const Operand x = source(n.a, (*e_)[n.a].bytes == 8);
        const Gp d = target(n.a, wanted);
        move((*e_)[n.a].bytes == 8 ? d.r64() : d, x);
        emit(d);
        done(n.a);
        return d;
    }
    // d = op a, from a register or from memory
    Gp from(asmjit::InstId id, const Node& n, const Gp* wanted, unsigned bytes = 4, bool wide = false) {
        Operand x = source(n.a);
        if (x.is_imm()) {
            x = value(n.a);
        }
        const Gp d = target(n.a, wanted);
        a_.emit(id, wide ? d.r64() : d, bytes == 4 ? x : narrow(x, bytes));
        done(n.a);
        return d;
    }

    Gp add(const Node& n, const Gp* wanted) {
        const Node& b = (*e_)[n.b];
        if (n.bytes == 8) {
            return two(Inst::kIdAdd, n, true, wanted);
        }
        if (n.a == n.b || (in_state(n.a) && !is_worked_out(n.a)) || (in_state(n.b) && !is_worked_out(n.b))) {
            return two(Inst::kIdAdd, n, true, wanted);
        }
        prepare_if_work(n.a);
        if (b.kind == Kind::Constant) {
            const Gp x = value(n.a);
            return sum_with(n, x, int32_t(uint32_t(b.number)), wanted);
        }
        if (b.kind == Kind::ShiftLeft && e_->is_constant(b.b) && (*e_)[b.b].number <= 3 && uses_[n.b] == 1 &&
            !is_worked_out(n.b) && !(in_state(b.a) && !is_worked_out(b.a))) {
            const Gp index = value(b.a);
            const Gp x = value(n.a);
            const Gp d = target(n.a, wanted);
            a_.lea(d, ptr(x.r64(), index.r64(), uint32_t((*e_)[b.b].number)));
            done(b.a);
            done(b.b);
            done(n.a);
            uses_[n.b]--;
            return d;
        }
        prepare_if_work(n.b);
        const Gp x = value(n.a);
        const Gp y = value(n.b);
        const Gp d = is_last_in_temporary(n.b) ? kTemporaries[size_t(places_[n.b].index)]
                     : is_last_in_temporary(n.a) || wanted == nullptr ? target(n.a, nullptr)
                                                                      : *wanted;
        if (d.id() == x.id()) {
            a_.add(d, y);
            touched = true;
        } else if (d.id() == y.id()) {
            a_.add(d, x);
            touched = true;
        } else {
            a_.lea(d, ptr(x.r64(), y.r64()));
        }
        done(n.a);
        done(n.b);
        return d;
    }
    Gp sum_with(const Node& n, const Gp& x, int32_t by, const Gp* wanted) {
        const Gp d = target(n.a, wanted);
        if (d.id() == x.id()) {
            a_.add(d, imm(by));
            touched = true;
        } else {
            a_.lea(d, ptr(x.r64(), by));
        }
        done(n.a);
        done(n.b);
        return d;
    }

    // By a number that is not known: 32 and more leave nothing, or the sign
    Gp shift(const Node& n, const Gp* wanted) {
        prepare_if_work(n.a);
        prepare_if_work(n.b);
        const Gp y = value(n.b);
        const Gp x = value(n.a);
        touched = true;
        Gp t, d;  // (y is let go as soon as can be: this is what takes the most registers)
        if (n.kind == Kind::ShiftAlgebraic) {
            t = temporary();
            a_.mov(t, imm(31));
            a_.cmp(y, t);
            a_.cmovb(t, y);
            done(n.b);
            d = target(n.a, wanted, t);
            a_.sarx(d, x, t);
        } else if (n.kind == Kind::RotateRight) {
            t = temporary();
            a_.mov(t, y);
            a_.and_(t, imm(31));
            done(n.b);
            d = temporary();  // (twice in a row, to be shifted down)
            a_.mov(d, x);
            a_.shl(d.r64(), imm(32));
            a_.or_(d.r64(), x.r64());
            a_.shrx(d.r64(), d.r64(), t.r64());
            a_.mov(d, d);
        } else {
            d = target(n.a, wanted, y);
            a_.cmp(y, imm(32));
            if (n.kind == Kind::ShiftLeft) a_.shlx(d, x, y); else a_.shrx(d, x, y);
            done(n.b);
            t = temporary();  // (leaves the host's flags)
            a_.sbb(t, t);
            a_.and_(d, t);
        }
        give_back(t);
        done(n.a);
        return d;
    }

    Gp select(const Node& n, const Gp* wanted) {
        prepare_if_work(n.a);
        prepare_if_work(n.b);
        Operand x = source(n.a);
        if (x.is_imm()) {
            x = value(n.a);
        }
        const Operand y = source(n.b);
        const CondCode c = test(n.c);
        const Gp d = target(n.b, wanted, x);
        move(d, y);
        a_.emit(Inst::cmovcc_from_cond(c), d, x);
        done(n.c);
        done(n.a);
        done(n.b);
        return d;
    }

    // A float to a whole number, towards zero: in range, or the helper saturates. (Truncation raises Inexact on x86 for
    // some that are not.)
    Gp to_integer(const Node& n) {
        const bool dbl = (*e_)[n.a].bytes == 8;
        const bool is_unsigned = n.kind == Kind::ToUnsigned;
        const Vec v = vector(n.a);
        const Vec limit = new_vector();
        const Gp t = temporary();
        const auto bound = [&](double to) {
            if (dbl) {
                a_.mov(t.r64(), imm(std::bit_cast<uint64_t>(to)));
                a_.movq(limit, t.r64());
                a_.ucomisd(v, limit);
            } else {
                a_.mov(t, imm(std::bit_cast<uint32_t>(static_cast<float>(to))));
                a_.movd(limit, t);
                a_.ucomiss(v, limit);
            }
        };
        bound(is_unsigned ? 4294967296.0 : 2147483648.0);
        a_.jae(slow);
        bound(is_unsigned ? -1.0 : -2147483648.0);
        if (is_unsigned) a_.jbe(slow); else a_.jb(slow);  // (or a NaN)
        if (dbl) a_.cvttsd2si(t.r64(), v); else a_.cvttss2si(t.r64(), v);
        a_.mov(t, t);
        return t;
    }

    void set_sign(const Gp& r, const Node& n) {
        const auto top = imm(n.bytes == 8 ? 63 : 31);
        if (n.kind == Kind::FloatNegative) a_.btc(r, top); else a_.btr(r, top);
        touched = true;
    }
    Vec new_vector() {
        if (vectors_ == 8) {
            throw sim::jit::JitError("armv7 jit: an instruction needs more vector registers than there are");
        }
        return xmm(uint32_t(vectors_++));
    }
    // To `slow` when the result in `r` is a NaN or of the smallest normal magnitude (see translator_x86_64.cpp).
    void check(const Vec& r, bool dbl) {
        touched = true;
        const Gp v = temporary();
        if (dbl) {
            const Gp limit = temporary();
            a_.movq(v.r64(), r);
            a_.add(v.r64(), v.r64());  // the sign off
            a_.mov(limit.r64(), imm(0xFFE0000000000000ull));
            a_.cmp(v.r64(), limit.r64());
            a_.ja(slow);
            a_.mov(limit.r64(), imm(0x0020000000000000ull));
            a_.cmp(v.r64(), limit.r64());
            a_.je(slow);
            give_back(limit);
        } else {
            a_.movd(v, r);
            a_.add(v, v);
            a_.cmp(v, imm(int32_t(0xFF000000u)));
            a_.ja(slow);
            a_.cmp(v, imm(0x01000000));
            a_.je(slow);
        }
        give_back(v);
    }

    Gp load(const Node& n, const Gp* wanted, bool with_sign) {
        const auto k = size_t(n.number);
        const Effect::Access& access = e_->accesses[k];
        const Gp d = wanted != nullptr ? *wanted : temporary();
        const Mem at = memory(k, access.bytes);
        switch (access.bytes) {
            case 1: case 2: if (with_sign) a_.movsx(d, at); else a_.movzx(d, at); break;
            case 4: a_.mov(d, at); break;
            default: a_.mov(d.r64(), at); break;
        }
        if (--loads_ == 0) {
            free_memory();
        }
        return d;
    }

    Gp compute(uint8_t k, const Gp* wanted) {
        const Node& n = (*e_)[k];
        const auto fresh = [&] { return wanted != nullptr ? *wanted : temporary(); };
        const auto by_constant = [&] { return imm((*e_)[n.b].number); };
        switch (n.kind) {
            case Kind::Constant: {
                const Gp d = fresh();
                if (n.bytes == 8) a_.mov(d.r64(), imm(n.number)); else a_.mov(d, imm(uint32_t(n.number)));
                return d;
            }
            case Kind::Register: {
                const Gp d = fresh();
                a_.mov(d, reg_mem(unsigned(n.number)));
                return d;
            }
            case Kind::Element: {
                const Gp d = fresh();
                const Mem at = *in_state(k);
                if (n.bytes == 8) a_.mov(d.r64(), at); else if (n.bytes == 4) a_.mov(d, at); else a_.movzx(d, at);
                return d;
            }
            case Kind::Loaded: return load(n, wanted, false);
            case Kind::Fpscr: {
                harvest_fp_flags();
                const Gp d = fresh();
                a_.mov(d, dword_ptr(kState, kStateFpscr));
                return d;
            }
            case Kind::Add: return add(n, wanted);
            case Kind::Subtract:
                if (n.bytes == 4 && e_->is_constant(n.b) && !(in_state(n.a) && !is_worked_out(n.a)) &&
                    !e_->is_constant(n.a)) {
                    const Gp x = value(n.a);
                    return sum_with(n, x, int32_t(0u - uint32_t((*e_)[n.b].number)), wanted);
                }
                return two(Inst::kIdSub, n, false, wanted);
            case Kind::AddWithCarry: case Kind::SubtractWithCarry: return with_flags(k, wanted);
            case Kind::And:
                if (const Node& mask = (*e_)[n.b]; n.bytes == 4 && mask.kind == Kind::Constant &&
                                                   (mask.number == 0xFF || mask.number == 0xFFFF)) {
                    done(n.b);
                    return from(Inst::kIdMovzx, n, wanted, mask.number == 0xFF ? 1 : 2);
                }
                return two(Inst::kIdAnd, n, true, wanted);
            case Kind::Or: return two(Inst::kIdOr, n, true, wanted);
            case Kind::Xor: return two(Inst::kIdXor, n, true, wanted);
            case Kind::Not: return one(n, wanted, [&](const Gp& d) { a_.not_(n.bytes == 8 ? d.r64() : d); });
            case Kind::Multiply:
                if (e_->is_constant(n.b)) {
                    const Gp x = value(n.a);
                    const Gp d = target(n.a, wanted);
                    a_.imul(d, x, imm(int32_t(uint32_t((*e_)[n.b].number))));
                    touched = true;
                    done(n.a);
                    done(n.b);
                    return d;
                }
                return two(Inst::kIdImul, n, true, wanted);
            case Kind::ShiftLeft: case Kind::ShiftRight: case Kind::ShiftAlgebraic: {
                if (!e_->is_constant(n.b)) {
                    return shift(n, wanted);
                }
                done(n.b);
                return one(n, wanted, [&](const Gp& d) {
                    if (n.kind == Kind::ShiftLeft) a_.shl(d, by_constant());
                    else if (n.kind == Kind::ShiftRight) a_.shr(d, by_constant());
                    else a_.sar(d, by_constant());
                    touched = true;
                });
            }
            case Kind::RotateRight: {
                if (!e_->is_constant(n.b)) {
                    return shift(n, wanted);
                }
                const Operand x = source(n.a);
                const Gp d = target(n.a, wanted);
                a_.emit(Inst::kIdRorx, d, x, by_constant());
                done(n.a);
                done(n.b);
                return d;
            }
            case Kind::LeadingZeros: touched = true; return from(Inst::kIdLzcnt, n, wanted);
            case Kind::BytesReversed: return one(n, wanted, [&](const Gp& d) { a_.bswap(d); });
            case Kind::Extended:
                if (const Node& of = (*e_)[n.a]; of.kind == Kind::Loaded && uses_[n.a] == 1 && !is_worked_out(n.a) &&
                                                 e_->accesses[of.number].bytes == n.number) {
                    uses_[n.a]--;
                    return load(of, wanted, true);
                }
                return from(Inst::kIdMovsx, n, wanted, unsigned(n.number));
            case Kind::Product: {
                prepare_if_work(n.a);
                prepare_if_work(n.b);
                const Gp y = value(n.b);
                const Operand x = source(n.a);
                const Gp d = target(n.a, wanted, y);
                move(d, x);
                a_.imul(d.r64(), y.r64());
                touched = true;
                done(n.a);
                done(n.b);
                return d;
            }
            case Kind::SignedProduct: {
                prepare_if_work(n.a);
                prepare_if_work(n.b);
                Operand y = source(n.b);
                Operand x = source(n.a);
                if (y.is_imm()) y = value(n.b);
                if (x.is_imm()) x = value(n.a);
                const Gp d = temporary();
                const Gp t = temporary();
                a_.emit(Inst::kIdMovsxd, d.r64(), x);
                a_.emit(Inst::kIdMovsxd, t.r64(), y);
                a_.imul(d.r64(), t.r64());
                touched = true;
                give_back(t);
                done(n.a);
                done(n.b);
                return d;
            }
            case Kind::Widened: return from(Inst::kIdMov, n, wanted);
            case Kind::SignWidened: return from(Inst::kIdMovsxd, n, wanted, 4, true);
            case Kind::Joined: {
                prepare_if_work(n.a);
                prepare_if_work(n.b);
                const Gp low = value(n.b);
                const Operand high = source(n.a);
                const Gp d = target(n.a, wanted, low);
                move(d, high);
                a_.shl(d.r64(), imm(32));
                a_.or_(d.r64(), low.r64());
                touched = true;
                done(n.a);
                done(n.b);
                return d;
            }
            case Kind::Repeated: {
                const Gp d = n.number == 4 ? from(Inst::kIdMov, n, nullptr)
                                           : from(Inst::kIdMovzx, n, nullptr, unsigned(n.number));
                const bool was_free = temporary_of(d) >= 0 && owners_[size_t(temporary_of(d))] == kFree;
                if (was_free) {
                    owners_[size_t(temporary_of(d))] = kTaken;
                }
                const Gp t = temporary();
                a_.mov(t.r64(), imm(~uint64_t(0) / ((uint64_t(1) << (8 * n.number)) - 1)));
                a_.imul(d.r64(), t.r64());
                touched = true;
                give_back(t);
                return d;
            }
            case Kind::Part:
                return one(n, wanted, [&](const Gp& d) {
                    if (n.number != 0) {
                        a_.shr(d.r64(), imm(n.number));
                        touched = true;
                    }
                    if (n.number != 32) {
                        a_.mov(d, d);
                    }
                });
            case Kind::Select: return select(n, wanted);
            case Kind::FloatNegative: case Kind::FloatMagnitude:
                if (!is_float(k)) {
                    return one(n, wanted, [&](const Gp& d) { set_sign(n.bytes == 8 ? d.r64() : d, n); });
                }
                [[fallthrough]];
            case Kind::FloatSum: case Kind::FloatDifference: case Kind::FloatProduct: case Kind::FloatQuotient:
            case Kind::FloatRoot: case Kind::ToDouble: case Kind::ToSingle: case Kind::FromInteger:
            case Kind::FromUnsigned: {
                uses_[k]++;  // (vector() has it used up)
                const Vec v = vector(k);
                const Gp d = fresh();
                if (n.bytes == 8) a_.movq(d.r64(), v); else a_.movd(d, v);
                return d;
            }
            case Kind::ToInteger: case Kind::ToUnsigned: return to_integer(n);
            case Kind::OldFlag: case Kind::Carried: case Kind::NoBorrow: case Kind::SumOverflows:
            case Kind::DifferenceOverflows: case Kind::Zero: case Kind::Equal: case Kind::Less:
            case Kind::SignedLess: case Kind::Bit: case Kind::Flip: {
                const int uses = std::exchange(uses_[k], 1);  // (or test() would ask for the value)
                const CondCode c = test(k);
                uses_[k] = uses;
                const Gp d = temporary();
                a_.set(c, d.r8());
                a_.movzx(d, d.r8());
                return d;
            }
            case Kind::CarryOf: break;
        }
        throw sim::jit::JitError("armv7 jit: a carry on its own");
    }

    Assembler& a_;
    int32_t context_;
    const Effect* e_ = nullptr;
    std::array<int, Effect::kNodes> uses_{};
    std::array<Place, Effect::kNodes> places_{};
    std::array<int, 4> owners_{};
    std::array<int, 4> pins_{};
    uint32_t spilled_ = 0;
    int vectors_ = 0;
    int loads_ = 0;
};

}  // namespace sim::armv7::jit::x86_64
