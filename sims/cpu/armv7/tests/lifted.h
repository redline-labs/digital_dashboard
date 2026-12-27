// The same instruction as P-code and on the interpreter, for the test of lift.h.
#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <random>
#include <vector>

#include "armv7/interp.h"
#include "armv7/lift.h"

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

struct LiftedMemory : Memory {
    bool returned = false;  // from an exception

    uint32_t user(uint32_t which, uint32_t a, uint32_t b) {
        using Numbers = Interp<InterpretedMemory>;
        switch (UserOp(which)) {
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
            case UserOp::ClearExclusive: case UserOp::ReadCp15: case UserOp::WriteCp15: case UserOp::ReadCpsr:
            case UserOp::ReadSpsr: case UserOp::WriteCpsr: case UserOp::WriteSpsr: case UserOp::EnableInterrupts:
            case UserOp::DisableInterrupts: case UserOp::ChangeMode: case UserOp::SetBigEndian:
            case UserOp::SystemCall: case UserOp::SecureMonitorCall: case UserOp::Breakpoint:
            case UserOp::WaitForInterrupt: case UserOp::WaitForEvent: case UserOp::SendEvent:
            case UserOp::SaveReturnState: case UserOp::LoadUserRegisters: case UserOp::StoreUserRegisters:
            case UserOp::Count_:
                break;
        }
        throw which;
    }
};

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
    }

    // What is not the same after it; "" if nothing is.
    const char* difference(uint32_t pc, const Insn& in, const Around& around = {});
};

inline const char* Pair::difference(uint32_t pc, const Insn& in, const Around& around) {
    namespace reg = pcode_register;
    using Evaluator = pcode::Evaluator<LiftedMemory, std::endian::little, reg::kEnd, uint64_t>;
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
    Evaluator p(lifted);
    for (unsigned n = 0; n < 15; ++n) {
        p.set(reg::gpr(n), s.r[n]);
    }
    for (const auto& [at, bit] : flags) {
        p.set(reg::flag(at), s.cpsr >> bit & 1);
    }
    p.run(*block);

    const uint32_t next = pc + in.length;
    s.pc = next;
    const uint32_t before = s.cpsr;
    if (condition_passed(before, around.it.value_or(in.cond))) {
        Interp<InterpretedMemory> d{s, memory, pc, s.thumb(), around.it.has_value(), before};
        if (!perform(d, in)) {
            return "the interpreter does not have it";
        }
        if (d.stopped()) {  // it was not aligned, which the P-code does not tell of
            for (const uint16_t a : lifted.written) {
                lifted.bytes[a] = memory.bytes[a];
            }
            return "";
        }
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
    if ((p.flow == Flow::Call) != (PcodeDomain::calls(in) && condition_passed(before, around.it.value_or(in.cond)))) {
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
