// The same instruction as P-code and on the interpreter, for the test of lift.h.
#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "armv7/cpu.h"
#include "armv7/interp.h"
#include "armv7/lift.h"
#include "armv7/neon.h"

namespace sim::armv7::test {

// 64 KB, over and over.
struct Memory {
    std::array<uint8_t, 0x10000> bytes{};
    std::vector<uint16_t> written;
    bool held = false;

    uint8_t read8(uint32_t a) const { return bytes[uint16_t(a)]; }
    void write8(uint32_t a, uint8_t v) {
        bytes[uint16_t(a)] = v;
        written.push_back(uint16_t(a));
    }
};

struct InterpretedMemory : Memory {
    Fault load(uint32_t ea, unsigned size, uint32_t* v, bool) const {
        *v = 0;
        for (unsigned k = 0; k < size; ++k) {
            *v |= uint32_t{read8(ea + k)} << (8 * k);
        }
        return {};
    }
    Fault store(uint32_t ea, unsigned size, uint32_t v, bool) {
        for (unsigned k = 0; k < size; ++k) {
            write8(ea + k, uint8_t(v >> (8 * k)));
        }
        return {};
    }
    Fault exclusive_mark(uint32_t, unsigned) {
        held = true;
        return {};
    }
    Fault exclusive_check(uint32_t, unsigned, bool* pass) {
        *pass = held;
        held = false;
        return {};
    }
    void exclusive_clear() { held = false; }
    static void privilege_changed() {}
    static Stop on_exception(Vector, uint32_t) { return {}; }
};

// Whether it is Advanced SIMD that semantics.h leaves to each engine
constexpr bool is_named(const Insn& in) {
    return in.op >= Op::NeonThreeSame && !has_shared_semantics(in) && in.op != Op::Count_;
}

struct LiftedMemory : Memory {
    bool returned = false;  // from an exception
    CpuState machine;       // for what is asked of its status registers
    Insn insn;              // what is being run

    void user(const pcode::Op& op, auto& p) {
        const auto operand = [&](size_t k) { return k < op.inputs ? p.get(op.in[k]) : 0; };
        const uint32_t which = op.in[0].offset;
        if (which >= uint32_t(UserOp::Count_)) {
            elements(op, p);
        } else if (UserOp(which) >= UserOp::Deinterleave2 && UserOp(which) <= UserOp::Interleave4) {
            p.set(op.out, interleaved(op, p));
        } else {
            p.set(op.out, user(UserOp(which), uint32_t(operand(1)), uint32_t(operand(2))));
        }
    }

   private:
    uint32_t user(UserOp which, uint32_t a, uint32_t b) {
        using Numbers = Interp<InterpretedMemory>;
        InterpretedMemory none;
        const Numbers d{machine, none, 0, false, false, 0};
        switch (which) {
            case UserOp::SaturateSigned: return Numbers::saturated<true>(a, b);
            case UserOp::SaturateUnsigned: return Numbers::saturated<false>(a, b);
            case UserOp::SaturatedSum: return Numbers::saturated_sum(a, b);
            case UserOp::SaturatedDifference: return Numbers::saturated_difference(a, b);
            case UserOp::ReverseBytes: return Numbers::bytes_reversed(a);
            case UserOp::ReverseBits: return Numbers::bits_reversed(a);
            case UserOp::MarkExclusive: held = true; return 0;
            case UserOp::ClaimExclusive: {
                const bool was = held;
                held = false;
                return was ? 1 : 0;
            }
            case UserOp::RestoreStatus: returned = true; return 0;
            case UserOp::ReadFpscr: return d.extension_register(1);
            case UserOp::WriteFpscr: d.set_extension_register(1, a); return 0;
            case UserOp::ReadExtensionRegister: return d.extension_register(a);
            case UserOp::WriteExtensionRegister: d.set_extension_register(a, b); return 0;
            case UserOp::ToHalf: return d.to_half(a);
            case UserOp::FromHalf: return d.from_half(a);
            case UserOp::ClearExclusive: case UserOp::ReadCp15: case UserOp::WriteCp15: case UserOp::ReadCpsr:
            case UserOp::ReadSpsr: case UserOp::WriteCpsr: case UserOp::WriteSpsr: case UserOp::EnableInterrupts:
            case UserOp::DisableInterrupts: case UserOp::ChangeMode: case UserOp::SetBigEndian:
            case UserOp::SystemCall: case UserOp::SecureMonitorCall: case UserOp::Breakpoint: case UserOp::Trap:
            case UserOp::WaitForInterrupt: case UserOp::WaitForEvent: case UserOp::SendEvent:
            case UserOp::SaveReturnState: case UserOp::LoadUserRegisters: case UserOp::StoreUserRegisters:
            case UserOp::Deinterleave2: case UserOp::Deinterleave3: case UserOp::Deinterleave4:
            case UserOp::Interleave2: case UserOp::Interleave3: case UserOp::Interleave4: case UserOp::Count_:
                break;
        }
        throw which;
    }

    // Element e of register k is number e * members + k in memory.
    static uint64_t interleaved(const pcode::Op& op, const auto& p) {
        const uint32_t which = op.in[0].offset;
        const bool loads = which <= uint32_t(UserOp::Deinterleave4);
        const uint32_t members = 2 + which - uint32_t(loads ? UserOp::Deinterleave2 : UserOp::Interleave2);
        const uint32_t k = op.in[1].offset;
        const uint32_t bits = op.in[2].offset;
        const uint32_t each = 64 / bits;
        const auto element = [&](uint32_t word, uint32_t n) {
            const auto words = p.get(op.in[3 + word / 2]);
            return uint64_t(words >> (64 * (word % 2) + bits * n)) & (~uint64_t{0} >> (64 - bits));
        };
        uint64_t r = 0;
        for (uint32_t n = 0; n < each; ++n) {
            const uint32_t in_memory = n * members + k;
            const uint32_t in_word = k * each + n;
            r |= (loads ? element(in_memory / each, in_memory % each) : element(in_word % members, in_word / members))
                 << (bits * n);
        }
        return r;
    }

    // The interpreter's, on nothing but the operands: they go to other registers than the instruction's, by the order
    // in which lift.h says they are, and whatever else it looks at is not zero.
    void elements(const pcode::Op& op, auto& p) {
        using neon::Form;
        const auto which = NeonOp(insn.sub);
        const neon::Operation what = neon::operation(which);
        const uint32_t sign = insn.flags & flag::kUnsigned;
        if (op.in[0].offset != user_operation(which, sign != 0)) {
            throw which;
        }
        CpuState s;
        s.d.fill(0xA5C3'96F0'1234'8765);
        s.fpscr = machine.fpscr;
        Insn in;
        in.sub = insn.sub;
        in.rd = 0, in.rn = 8, in.rm = 16;
        in.flags = sign;
        size_t next = 1;
        const auto to_register = [&](uint32_t n) {
            const pcode::Varnode v = op.in.at(next++);
            const auto value = p.get(v);
            if (v.size < 8) {
                s.d.at(n) = uint64_t(value);  // a scalar, which is element 0 then
            } else {
                s.d.at(n) = uint64_t(value);
                if (v.size == 16) {
                    s.d.at(n + 1) = uint64_t(value >> 64);
                }
            }
            return v.size / 8u;
        };
        const auto number = [&] { return uint32_t(p.get(op.in.at(next++))); };
        if (what.keeps) {
            to_register(in.rd);
        }
        if (op.out.size == 16) {
            in.flags |= flag::kQuad;
        }
        switch (what.form) {
            case Form::Same: case Form::Long: case Form::Wide: case Form::Narrow: case Form::Scalar:
            case Form::LongScalar: case Form::Extract:
                to_register(in.rn);
                to_register(in.rm);
                break;
            case Form::Reversed:
                to_register(in.rm);
                to_register(in.rn);
                break;
            case Form::Table:
                in.imm = to_register(in.rn);
                in.imm += op.inputs - next > 1 ? to_register(in.rn + 2u) : 0;
                to_register(in.rm);
                break;
            case Form::Shift: case Form::LongShift: case Form::NarrowShift: case Form::Unary: case Form::LongUnary:
            case Form::NarrowUnary: case Form::WithZero: case Form::Exchange:
                to_register(in.rm);
                break;
            case Form::Immediate: case Form::Repeat: case Form::Structure: throw which;
        }
        if (what.form == Form::Extract) {
            in.imm = number();
        } else if (what.form != Form::Table) {
            if (what.form == Form::Shift || what.form == Form::LongShift || what.form == Form::NarrowShift ||
                what.form == Form::WithZero) {
                in.imm2 = number();
            }
            in.size = uint8_t(number() / 8);
        }
        const bool other = what.form == Form::Exchange && number() != 0;
        if (next != op.inputs || !neon::execute(s, in)) {
            throw std::runtime_error(std::string(what.name) + ": not the operands that lift.h says");
        }
        const uint32_t from = other ? in.rm : in.rd;
        using Word = decltype(p.get(op.out));
        p.set(op.out, op.out.size == 16 ? Word(s.d.at(from + 1)) << 64 | s.d.at(from) : Word(s.d.at(from)));
    }
};

// Whether they differ in nothing but which NaN there is.
inline bool are_no_numbers(uint64_t a, uint64_t b, bool is_double) {
    if (is_double) {
        return std::isnan(std::bit_cast<double>(a)) && std::isnan(std::bit_cast<double>(b));
    }
    const auto same = [&](unsigned up) {
        const auto x = uint32_t(a >> up);
        const auto y = uint32_t(b >> up);
        return x == y || (std::isnan(std::bit_cast<float>(x)) && std::isnan(std::bit_cast<float>(y)));
    };
    return same(0) && same(32);
}

// Both sides on the same machine; nothing is left of a comparison but what the next one overwrites.
struct Pair {
    CpuState s;
    InterpretedMemory memory;
    LiftedMemory lifted;

    explicit Pair(std::mt19937& random) {
        for (size_t a = 0; a < memory.bytes.size(); ++a) {
            memory.bytes[a] = lifted.bytes[a] = uint8_t(random());
        }
    }

    void shuffle(std::mt19937& random, bool thumb) {
        constexpr auto kEdges = std::to_array<uint32_t>(
            {0, 1, 2, 31, 32, 33, 255, 256, 0x7FFFFFFF, 0x80000000, 0x80000001, ~1u, ~0u, 0xFFFF, 0x80008000});
        s = {};
        const uint32_t aligned = random() % 4 == 0 ? ~7u : ~0u;  // for what faults if it is not
        for (uint32_t& r : s.r) {
            r = (random() % 3 == 0 ? kEdges[random() % kEdges.size()] : uint32_t(random())) & aligned;
        }
        s.r[15] = 0;  // what an instruction that may not name the PC there reads, on both sides
        s.cpsr = (uint32_t(random()) & 0xF80F0000) | uint32_t(Mode::Svc) | (thumb ? kCpsrT : 0);
        s.current_spsr() = uint32_t(Mode::Svc) | (random() % 2 == 0 ? kCpsrT : 0);
        s.cp15.sctlr &= ~kSctlrA;
        memory.held = lifted.held = random() % 2 == 0;
        s.cp15.cpacr = 0xF << 20;
        s.fpexc = kFpexcEn;
        s.fpscr = uint32_t(random()) & (kFpscrNzcv | kFpscrAhp);
        for (uint64_t& d : s.d) {
            d = extension_value(random);
        }
    }

    // Often numbers that calculate with each other, in either precision, and that fit an integer
    static uint64_t extension_value(std::mt19937& random) {
        constexpr auto kSingles = std::to_array<float>({0.0F, -0.0F, 1.0F, -1.5F, 0.5F, 2.5F, 65536.0F, -40000.0F,
                                                        std::numeric_limits<float>::infinity(),
                                                        std::numeric_limits<float>::quiet_NaN()});
        const auto single = [&] {
            const float some = float(int32_t(random()) >> (random() % 32)) / float(1u << (random() % 20));
            return random() % 4 == 0 ? kSingles[random() % kSingles.size()] : some;
        };
        switch (random() % 4) {
            case 0: return uint64_t{random()} << 32 | random();
            case 1: return std::bit_cast<uint64_t>(double(single()));
            case 2: return std::bit_cast<uint64_t>(double(int32_t(random())) / double(1u << (random() % 24)));
            default: {
                const uint64_t high = std::bit_cast<uint32_t>(single());
                return high << 32 | std::bit_cast<uint32_t>(single());
            }
        }
    }

    // What is not the same after it; "" if nothing is.
    const char* difference(uint32_t pc, const Insn& in, const Around& around = {});
};

inline const char* Pair::difference(uint32_t pc, const Insn& in, const Around& around) {
    namespace reg = pcode_register;
    using Evaluator = pcode::Evaluator<LiftedMemory, std::endian::little, reg::kEnd, unsigned __int128>;
    using Flow = Evaluator::Flow;
    const auto block = lift(pc, in, around);
    if (!block) {
        return "it was not lifted";
    }
    lifted.returned = false;
    lifted.written.clear();
    memory.written.clear();
    const auto flags = std::to_array<std::pair<uint32_t, unsigned>>(
        {{reg::kN, 31}, {reg::kZ, 30}, {reg::kC, 29}, {reg::kV, 28}, {reg::kQ, 27}, {reg::kGe, 16}, {reg::kGe + 1, 17},
         {reg::kGe + 2, 18}, {reg::kGe + 3, 19}});
    const auto float_flags = std::to_array<std::pair<uint32_t, unsigned>>(
        {{reg::kFloatN, 31}, {reg::kFloatZ, 30}, {reg::kFloatC, 29}, {reg::kFloatV, 28}});
    lifted.machine = s;
    lifted.insn = in;
    Evaluator p(lifted);
    for (unsigned n = 0; n < 15; ++n) {
        p.set(reg::gpr(n), s.r[n]);
    }
    for (const auto& [at, bit] : flags) {
        p.set(reg::flag(at), s.cpsr >> bit & 1);
    }
    for (const auto& [at, bit] : float_flags) {
        p.set(reg::flag(at), s.fpscr >> bit & 1);
    }
    for (unsigned n = 0; n < 32; ++n) {
        p.set(reg::extension(n, 8), s.d[n]);
    }
    p.run(*block);

    const uint32_t next = pc + in.length;
    s.pc = next;
    const uint32_t before = s.cpsr;
    if (condition_passed(before, around.it.value_or(in.cond))) {
        Interp<InterpretedMemory> d{s, memory, pc, s.thumb(), around.it.has_value(), before};
        bool stopped = false;
        if (is_named(in)) {
            detail::Exec<InterpretedMemory> own{s, memory, in, pc, s.thumb(), before};
            stopped = (in.op == Op::NeonLdStMulti ? own.structures() : own.neon()).kind != StopKind::None ||
                      s.mode() != uint32_t(Mode::Svc);
        } else if (!perform(d, in)) {
            return "the interpreter does not have it";
        }
        if (stopped || d.stopped()) {  // it was not aligned, which the P-code does not tell of
            for (const uint16_t a : lifted.written) {
                lifted.bytes[a] = memory.bytes[a];
            }
            return "";
        }
    }
    const bool is_float = in.op >= Op::VMla && in.op <= Op::VCvtHalf;
    if (is_float && in.op != Op::VCmp && in.op != Op::VCmpe && (s.fpscr & kFpscrIoc) != 0) {
        return "";  // what comes of no number, or of one that is too large, is not the same in C
    }
    if (lifted.returned) {
        return p.flow == Flow::Return ? "" : "it does not return";
    }
    if (p.flow == Flow::Return) {
        if (!PcodeDomain::returns(in)) {
            return "whether it returns";
        }
    } else {
        const uint32_t whole = s.thumb() ? ~1u : ~3u;
        if ((p.flow == Flow::Next ? next : p.target & whole) != s.pc) {
            return "where it goes";
        }
    }
    const bool calls = PcodeDomain::calls(in) || PcodeDomain::ends_with_a_call(in);
    if ((p.flow == Flow::Call) != (calls && condition_passed(before, around.it.value_or(in.cond)))) {
        return "whether it calls";
    }
    for (unsigned n = 0; n < 15; ++n) {
        if (p.get(reg::gpr(n)) != s.r[n]) {
            return "a register";
        }
    }
    for (const auto& [at, bit] : flags) {
        if (p.get(reg::flag(at)) != (s.cpsr >> bit & 1)) {
            return "a flag";
        }
    }
    for (const auto& [at, bit] : float_flags) {
        if (p.get(reg::flag(at)) != (s.fpscr >> bit & 1)) {
            return "a flag of the FPSCR";
        }
    }
    constexpr uint32_t kResults = kFpscrNzcv | kFpscrQc | 0x9F;  // what calculating leaves there
    if (s.fpexc != lifted.machine.fpexc || ((s.fpscr ^ lifted.machine.fpscr) & ~kResults) != 0) {
        return "a register of the extension's";
    }
    for (unsigned n = 0; n < 32; ++n) {
        const auto now = uint64_t(p.get(reg::extension(n, 8)));
        if (now != s.d[n] && !(is_float && are_no_numbers(now, s.d[n], in.has(flag::kDouble)))) {
            return "D0 to D31";
        }
    }
    if (memory.held != lifted.held) {
        return "the exclusive monitor";
    }
    // Either side may have written what the other did not.
    const char* what = "";
    for (const auto* const written : {&lifted.written, &memory.written}) {
        for (const uint16_t a : *written) {
            if (memory.bytes[a] != lifted.bytes[a]) {
                what = "what is in memory";
            }
            lifted.bytes[a] = memory.bytes[a];
        }
    }
    return what;
}

}  // namespace sim::armv7::test
