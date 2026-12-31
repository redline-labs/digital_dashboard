// The same instructions as P-code and on the interpreter, for the tests of lift.h and fuse.h.
#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

#include "hcs12/interp.h"
#include "hcs12/lift.h"

namespace sim::hcs12::test {

using Bytes = std::array<uint8_t, 0x10000>;

struct Memory {
    Bytes& bytes;
    std::vector<uint16_t>& written;

    uint8_t read(uint16_t a) const { return bytes.at(a); }
    void write(uint16_t a, uint8_t v) {
        bytes.at(a) = v;
        written.push_back(a);
    }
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
            case UserOp::ReadStatus: return status;
            case UserOp::WriteStatus: status = uint8_t(a); return 0;
            case UserOp::SoftwareInterrupt: case UserOp::Trap: case UserOp::Stop: case UserOp::Wait:
            case UserOp::Background: break;
        }
        throw which;
    }
};

// Both sides on the same machine; nothing is left of a comparison but what the next one overwrites.
struct Pair {
    CpuState s;
    Bytes bytes{};
    Bytes lifted{};
    std::vector<uint16_t> written;

    explicit Pair(std::mt19937& random) {
        for (size_t a = 0; a < bytes.size(); a++) {
            bytes.at(a) = lifted.at(a) = uint8_t(random());
        }
    }

    void shuffle(std::mt19937& random) {
        constexpr std::array<uint8_t, 10> kEdges{0x00, 0x01, 0x7F, 0x80, 0xFF, 0x0F, 0x10, 0xFE, 0x99, 0x9A};
        const auto byte = [&] { return random() % 3 == 0 ? kEdges.at(random() % kEdges.size()) : uint8_t(random()); };
        const auto word = [&] { return uint16_t((byte() << 8) | byte()); };
        s.d = word();
        s.x = word();
        s.y = word();
        s.sp = word();
        s.ccr = byte();
    }

    // What is not the same after `block`, and after the instructions `in` that it stands for; "" if nothing is.
    const char* difference(std::span<const Insn> in, const pcode::Block& block);
};

inline const char* Pair::difference(std::span<const Insn> in, const pcode::Block& block) {
    namespace at = pcode_register;
    using Evaluator = pcode::Evaluator<LiftedMemory, std::endian::big>;
    written.clear();
    LiftedMemory lifted_memory{{lifted, written}, s.ccr};
    Evaluator p(lifted_memory);
    p.set(at::word(at::kX), s.x);
    p.set(at::word(at::kD), s.d);
    p.set(at::word(at::kY), s.y);
    p.set(at::word(at::kSp), s.sp);
    for (const unsigned n : at::kFlagBits) {
        p.set(at::flag(n), (s.ccr >> n) & 1u);
    }
    p.run(block);

    const uint16_t sp = s.sp;
    const Op last = in.back().op;
    Memory m{bytes, written};
    const Interp d{m, s};
    for (const Insn& each : in) {
        s.pc = each.next;
        if (!perform(d, each)) {
            return "the interpreter does not have it";
        }
    }

    using Flow = Evaluator::Flow;
    const bool calls = last == Op::Jsr || last == Op::Bsr;
    const bool returns = last == Op::Rts;
    if ((p.flow == Flow::Call) != calls || (p.flow == Flow::Return) != returns) {
        return "whether it calls or returns";
    }
    if (!returns && s.pc != (p.flow == Flow::Next ? in.back().next : uint16_t(p.target))) {
        return "where it goes";
    }
    for (const unsigned n : {0u, 1u}) {
        if (p.get(at::flag(n)) != ((s.ccr >> n) & 1u)) {
            return "C or V";
        }
    }
    const bool divides = last == Op::Idiv || last == Op::Idivs || last == Op::Fdiv || last == Op::Ediv || last == Op::Edivs;
    if (divides && s.flag(ccr::kC | ccr::kV)) {
        return "";  // there is no quotient, and the manual leaves the rest open
    }
    for (const unsigned n : at::kFlagBits) {
        if (p.get(at::flag(n)) != ((s.ccr >> n) & 1u)) {
            return "a flag";
        }
    }
    if (p.get(at::word(at::kX)) != s.x || p.get(at::word(at::kD)) != s.d || p.get(at::word(at::kY)) != s.y) {
        return "a register";
    }
    if (((lifted_memory.status ^ s.ccr) & ccr::kI) != 0) {
        return "the interrupt mask";
    }
    if (p.get(at::word(at::kSp)) != (returns ? sp : s.sp)) {
        return "the stack pointer";
    }
    // Either side may have written what the other did not.
    const char* what = "";
    for (const uint16_t a : written) {
        const bool return_address = calls && uint16_t(a - s.sp) < 2;
        if (!return_address && bytes.at(a) != lifted.at(a)) {
            what = "what is in memory";
        }
        lifted.at(a) = bytes.at(a);
    }
    return what;
}

}  // namespace sim::hcs12::test
