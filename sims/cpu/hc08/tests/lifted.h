// The same instructions as P-code and on the interpreter, for the tests of lift.h and fuse.h.
#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <random>
#include <span>

#include "hc08/interp.h"
#include "hc08/lift.h"

namespace sim::hc08::test {

constexpr unsigned bit_of(unsigned v, unsigned n) { return (v >> n) & 1; }

using Bytes = std::array<uint8_t, 0x10000>;

struct Written {
    std::array<uint16_t, 8> at{};
    size_t count = 0;
    constexpr void add(uint16_t a) { at.at(count++) = a; }
};

struct Memory {
    Bytes& bytes;
    bool pin = true;
    Written written{};

    constexpr uint8_t read(uint16_t a) const { return bytes[a]; }
    constexpr void write(uint16_t a, uint8_t v) {
        bytes[a] = v;
        written.add(a);
    }
    constexpr bool irq_pin() const { return pin; }
};

struct LiftedMemory {
    Memory memory;
    uint8_t status;

    uint8_t read8(uint32_t a) const { return memory.read(uint16_t(a)); }
    void write8(uint32_t a, uint8_t v) { memory.write(uint16_t(a), v); }
    uint32_t user(uint32_t which, uint32_t a, uint32_t) {
        switch (UserOp(which)) {
            case UserOp::EnableInterrupts: status &= uint8_t(~ccr::kI); return 0;
            case UserOp::DisableInterrupts: status |= ccr::kI; return 0;
            case UserOp::InterruptsMasked: return bit_of(status, 3);
            case UserOp::IrqPin: return memory.pin;
            case UserOp::ReadStatus: return status | ccr::kOnes;
            case UserOp::WriteStatus: status = uint8_t(a); return 0;
            case UserOp::SoftwareInterrupt: case UserOp::Stop: case UserOp::Wait: break;
        }
        throw which;
    }
};

// Both sides on the same machine; nothing is left of a comparison but what the next one overwrites.
struct Pair {
    CpuState s;
    Bytes bytes{};
    Bytes lifted{};

    explicit Pair(std::mt19937& random) {
        for (size_t a = 0; a < bytes.size(); a++) {
            bytes[a] = lifted[a] = uint8_t(random());
        }
    }

    void shuffle(std::mt19937& random) {
        constexpr std::array<uint8_t, 10> kEdges{0x00, 0x01, 0x7F, 0x80, 0xFF, 0x0F, 0x10, 0xFE, 0x99, 0x9A};
        const auto byte = [&] { return random() % 3 == 0 ? kEdges[random() % kEdges.size()] : uint8_t(random()); };
        const auto word = [&] { return uint16_t((byte() << 8) | byte()); };
        s.a = byte();
        s.hx = word();
        s.sp = word();
        s.ccr = uint8_t(byte() | ccr::kOnes);
    }

    // What is not the same after `block`, and after the instructions `in` that it stands for; "" if nothing is.
    const char* difference(uint16_t pc, std::span<const Insn> in, const pcode::Block& block);
    const char* difference(uint16_t pc, const Insn& in) {
        const auto block = lift(pc, in);
        return block ? difference(pc, {&in, 1}, *block) : "it was not lifted";
    }
};

inline const char* Pair::difference(uint16_t pc, std::span<const Insn> in, const pcode::Block& block) {
    namespace reg = pcode_register;
    using Evaluator = pcode::Evaluator<LiftedMemory, std::endian::big>;
    LiftedMemory lifted_memory{{lifted, (s.a & 1) != 0}, s.ccr};
    Evaluator p(lifted_memory);
    p.set(reg::word(reg::kH), s.hx);
    p.set(reg::byte(reg::kA), s.a);
    p.set(reg::word(reg::kSp), uint16_t(s.sp + 1));
    for (const unsigned n : {0u, 1u, 2u, 4u, 7u}) {
        p.set(reg::flag(n), bit_of(s.ccr, n));
    }
    p.run(block);

    const uint16_t sp = s.sp;
    const Insn& last = in.back();
    const bool undefined = last.op == Op::Div && (s.x() == 0 || s.h() >= s.x());
    Memory m{bytes, (s.a & 1) != 0};
    const Interp d{m, s};
    uint16_t next = pc;
    s.pc = pc;
    for (const Insn& each : in) {
        const bool skipped = s.pc != next;  // by a branch over it
        next = uint16_t(next + each.length);
        if (skipped) {
            continue;
        }
        s.pc = next;
        if (!perform(d, each)) {
            return "the interpreter does not have it";
        }
    }

    using Flow = Evaluator::Flow;
    const bool calls = last.op == Op::Jsr || last.op == Op::Bsr;
    if ((p.flow == Flow::Call) != calls || (p.flow == Flow::Return) != (last.op == Op::Rts)) {
        return "whether it calls or returns";
    }
    if (last.op != Op::Rts && s.pc != (p.flow == Flow::Next ? next : p.target)) {
        return "where it goes";
    }
    if (undefined) {  // (the manual leaves A and H open)
        const bool carry = p.get(reg::flag(0)) == 1 && s.flag(ccr::kC);
        return carry ? "" : "the carry of a quotient that does not fit";
    }
    if (p.get(reg::word(reg::kH)) != s.hx || p.get(reg::byte(reg::kA)) != s.a) {
        return "a register";
    }
    for (const unsigned n : {0u, 1u, 2u, 4u, 7u}) {
        if (p.get(reg::flag(n)) != bit_of(s.ccr, n)) {
            return "a flag";
        }
    }
    if ((lifted_memory.status ^ s.ccr) & ccr::kI) {
        return "the interrupt mask";
    }
    if (p.get(reg::word(reg::kSp)) != uint16_t((last.op == Op::Rts ? sp : s.sp) + 1)) {
        return "the stack pointer";
    }
    // Either side may have written what the other did not.
    const char* what = "";
    for (const Written* const w : {&lifted_memory.memory.written, &m.written}) {
        for (size_t k = 0; k < w->count; k++) {
            const uint16_t a = w->at[k];
            const bool return_address = calls && uint16_t(sp - a) < 2;
            const bool pulled_again = in.size() > 1 && uint16_t(sp - a) < 2;
            if (!return_address && !pulled_again && bytes[a] != lifted[a]) {
                what = "what is in memory";
            }
            lifted[a] = bytes[a];
        }
    }
    return what;
}

}  // namespace sim::hc08::test
