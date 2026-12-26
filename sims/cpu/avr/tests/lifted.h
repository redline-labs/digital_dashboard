// The same instructions as P-code and on the interpreter, for the tests of lift.h and fuse.h.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <span>

#include "avr/interp.h"
#include "avr/lift.h"

namespace sim::avr::test {

constexpr unsigned bit_of(unsigned v, unsigned n) { return (v >> n) & 1; }

struct Written {
    std::array<uint16_t, 4> at{};
    size_t count = 0;
    constexpr void add(uint16_t a) { at.at(count++) = a; }
};

struct Memory {
    CpuState& s;
    Written* written = nullptr;
    constexpr uint8_t read(uint16_t a) const { return s.data[a]; }
    constexpr void write(uint16_t a, uint8_t v) const {
        s.data[a] = v;
        if (written != nullptr) {
            written->add(a);
        }
    }
    constexpr void write_bit(uint16_t a, unsigned n, bool on) const {
        write(a, uint8_t((s.data[a] & ~(1u << n)) | (on ? 1u << n : 0)));
    }
};

struct LiftedMemory {
    std::array<uint8_t, 0x10000>& data;
    const Flash& flash;
    uint8_t status;
    Written written{};

    uint8_t read8(uint32_t a) const { return a < kDataBase ? flash_byte(flash, uint16_t(a)) : data.at(a - kDataBase); }
    void write8(uint32_t a, uint8_t v) {
        written.add(uint16_t(a - kDataBase));
        data.at(a - kDataBase) = v;
    }
    uint32_t user(uint32_t which, uint32_t a, uint32_t b) {
        switch (UserOp(which)) {
            case UserOp::Segment: return segment(a, b);
            case UserOp::EnableInterrupts: status |= sreg::kI; return 0;
            case UserOp::DisableInterrupts: status &= uint8_t(~sreg::kI); return 0;
            case UserOp::InterruptsEnabled: return status >> 7;
            case UserOp::ReadStatus: return status;
            case UserOp::WriteStatus: status = uint8_t(a); return 0;
            case UserOp::Sleep: case UserOp::Break: case UserOp::ResetWatchdog: case UserOp::StoreFlash: break;
        }
        throw which;
    }
};

// Both sides on the same machine; nothing is left of a comparison but what the next one overwrites.
struct Pair {
    CpuState s;
    std::array<uint8_t, 0x10000> lifted{};
    Flash flash{};

    explicit Pair(std::mt19937& random) {
        for (size_t a = 0; a < s.data.size(); a++) {
            s.data[a] = lifted[a] = uint8_t(random());
        }
    }

    // Other registers, and other devices'.
    void shuffle(std::mt19937& random) {
        constexpr std::array<uint8_t, 8> kEdges{0x00, 0x01, 0x7F, 0x80, 0xFF, 0x0F, 0x10, 0xFE};
        for (size_t a = 0; a < 0x100; a++) {
            s.data[a] = lifted[a] = random() % 3 == 0 ? kEdges[random() % 8] : uint8_t(random());
        }
        // what lift.h takes for granted: no pointer is at the registers or beyond the memory
        for (const size_t high : {size_t{kX} + 1, size_t{kY} + 1, size_t{kZ} + 1, size_t{kSph}}) {
            s.data[high] = lifted[high] = uint8_t(2 + s.data[high] % 0x30);
        }
    }

    // What is not the same after `block`, and after the instructions `in` that it stands for; "" if nothing is.
    const char* difference(uint32_t pc, std::span<const Insn> in, const pcode::Block& block);
    const char* difference(uint32_t pc, const Insn& in) {
        const auto block = lift(pc, in, flash[(pc + in.words) & kPcMask]);
        return block ? difference(pc, {&in, 1}, *block) : "it was not lifted";
    }
};

inline const char* Pair::difference(uint32_t pc, std::span<const Insn> in, const pcode::Block& block) {
    namespace reg = pcode_register;
    LiftedMemory memory{lifted, flash, s.data[kSreg]};
    pcode::Evaluator<LiftedMemory> p(memory);
    for (uint32_t r = 0; r < 32; r++) {
        p.set(reg::byte(r), s.data[r]);
    }
    p.set(reg::word(reg::kSp), s.sp());
    for (unsigned n = 0; n < 7; n++) {
        p.set(reg::flag(n), bit_of(s.data[kSreg], n));
    }
    p.run(block);

    const uint16_t sp = s.sp();
    Written written;
    Memory m{s, &written};
    const Interp d{m, s, flash};
    uint32_t next = pc;
    s.pc = pc;
    for (const Insn& each : in) {
        const bool skipped = s.pc != next;
        next = (next + each.words) & kPcMask;
        if (skipped) {
            continue;
        }
        s.pc = next;
        if (!perform(d, each)) {
            return "the interpreter does not have it";
        }
    }

    using Flow = pcode::Evaluator<LiftedMemory>::Flow;
    const Insn& last = in.back();
    const bool makes_room = last.op == Op::Rcall && last.k == 0;
    const bool calls = !makes_room && (last.op == Op::Rcall || last.op == Op::Call || last.op == Op::Icall);
    if ((p.flow == Flow::Call) != calls || (p.flow == Flow::Return) != (last.op == Op::Ret)) {
        return "whether it calls or returns";
    }
    if (last.op != Op::Ret && s.pc != (p.flow == Flow::Next ? next : p.target / 2 & kPcMask)) {
        return "where it goes";
    }
    for (uint32_t r = 0; r < 32; r++) {
        if (p.get(reg::byte(r)) != s.data[r]) {
            return "a register";
        }
    }
    for (unsigned n = 0; n < 7; n++) {
        if (p.get(reg::flag(n)) != bit_of(s.data[kSreg], n)) {
            return "a flag";
        }
    }
    if ((memory.status ^ s.data[kSreg]) & sreg::kI) {
        return "the interrupt flag";
    }
    if (p.get(reg::word(reg::kSp)) != (calls || last.op == Op::Ret ? sp : s.sp())) {
        return "the stack pointer";
    }
    // Either side may have written what the other did not: a return address, a register of the P-code's.
    const char* what = "";
    for (const Written* const w : {&memory.written, &written}) {
        for (size_t k = 0; k < w->count; k++) {
            const uint16_t a = w->at[k];
            const bool apart = ((calls || makes_room) && a <= sp && sp - a < 2) || a < 0x20 || a == kSpl || a == kSph || a == kSreg;
            if (!apart && s.data[a] != lifted[a]) {
                what = "what is in memory";
            }
            lifted[a] = s.data[a];
        }
    }
    return what;
}

}  // namespace sim::avr::test
