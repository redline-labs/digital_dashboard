// The same instruction as P-code and on the interpreter, for the test of lift.h.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <vector>

#include "e200/interp.h"
#include "e200/lift.h"

namespace sim::e200::test {

// 64 KB, over and over.
using Bytes = std::array<uint8_t, 0x10000>;

struct Memory {
    Bytes bytes{};
    std::vector<uint16_t> written;

    uint8_t read8(uint32_t a) const { return bytes[uint16_t(a)]; }
    void write8(uint32_t a, uint8_t v) {
        bytes[uint16_t(a)] = v;
        written.push_back(uint16_t(a));
    }
};

struct InterpretedMemory : Memory {
    bool trapped = false;

    Fault load(uint32_t ea, unsigned size, uint32_t* v) const {
        *v = 0;
        for (unsigned k = 0; k < size; ++k) {
            *v = (*v << 8) | read8(ea + k);
        }
        return Fault::None;
    }
    Fault store(uint32_t ea, unsigned size, uint32_t v) {
        for (unsigned k = 0; k < size; ++k) {
            write8(ea + k, uint8_t(v >> (8 * (size - 1 - k))));
        }
        return Fault::None;
    }
    void translation_changed() const {}
    Stop on_interrupt(Vector v, uint32_t) {
        trapped |= v == Vector::Program;
        return {};
    }
};

// What a user operation does, on a machine of its own.
struct LiftedMemory : Memory {
    CpuState s;
    bool trapped = false;

    uint32_t user(uint32_t which, uint32_t a, uint32_t b) {
        uint32_t v = 0;
        InterpretedMemory none;
        switch (UserOp(which)) {
            case UserOp::ReadSpr: read_spr(s, uint16_t(a), &v); return v;
            case UserOp::WriteSpr: write_spr(s, none, uint16_t(a), b); return 0;
            case UserOp::ReadMsr: return s.msr;
            case UserOp::EnableInterrupts: s.msr |= kMsrEe; return 0;
            case UserOp::DisableInterrupts: s.msr &= ~kMsrEe; return 0;
            case UserOp::RestoreInterrupts: s.msr = (s.msr & ~kMsrEe) | (a & kMsrEe); return 0;
            case UserOp::Trap: trapped = true; return 0;
            case UserOp::Reserve:
                s.reserved = true;
                s.reservation = a;
                return 0;
            case UserOp::StoreConditional:
                v = s.reserved && s.reservation == a ? 1 : 0;
                for (unsigned k = 0; v != 0 && k < 4; ++k) {
                    write8(a + k, uint8_t(b >> (24 - 8 * k)));
                }
                s.reserved = false;
                return v;
            case UserOp::ClearCacheLine:
                for (uint32_t k = 0; k < 32; ++k) {
                    write8(a + k, 0);
                }
                return 0;
            case UserOp::SwapBytes2: return uint32_t{std::byteswap(uint16_t(a))};
            case UserOp::SwapBytes4: return std::byteswap(a);
            case UserOp::FromSignedFraction: return function_of(Spe::Cfsf)(0, a, &v);
            case UserOp::FromUnsignedFraction: return function_of(Spe::Cfuf)(0, a, &v);
            case UserOp::ToSignedFraction: return function_of(Spe::Ctsf)(0, a, &v);
            case UserOp::ToUnsignedFraction: return function_of(Spe::Ctuf)(0, a, &v);
            case UserOp::WriteMsr: case UserOp::SystemCall: case UserOp::Wait: case UserOp::WriteTlb:
            case UserOp::ReadTlb: case UserOp::SearchTlb: case UserOp::InvalidateTlb: case UserOp::Count_:
                break;
        }
        throw which;
    }
};

// Whether the SPE and IEEE agree about what the instruction does with these: ordinary numbers, and results that fit.
inline bool ordinary(const Insn& in, const CpuState& s) {
    const auto number = [](uint32_t v) {
        const float f = std::abs(std::bit_cast<float>(v));
        return f == 0 || (f > 1e-15F && f < 1e15F);  // (their products and quotients are ordinary too)
    };
    const auto below = [&s, &in](float limit) { return std::abs(std::bit_cast<float>(s.gpr[in.b])) < limit; };
    switch (in.op) {
        case Op::Efsadd: case Op::Efssub: case Op::Efsmul: case Op::Efscmpgt: case Op::Efscmplt: case Op::Efscmpeq:
        case Op::Efststgt: case Op::Efststlt: case Op::Efststeq:
            return number(s.gpr[in.a]) && number(s.gpr[in.b]);
        case Op::Efsdiv: return number(s.gpr[in.a]) && number(s.gpr[in.b]) && std::bit_cast<float>(s.gpr[in.b]) != 0;
        case Op::Efsctsi: case Op::Efsctsiz: return below(0x1p31F);
        case Op::Efsctui: case Op::Efsctuiz: return below(0x1p32F) && std::bit_cast<float>(s.gpr[in.b]) >= 0;
        case Op::Efsabs: case Op::Efsnabs: case Op::Efsneg: return number(s.gpr[in.a]);
        case Op::Divw: return !Interp<InterpretedMemory>::no_quotient<true>(s.gpr[in.a], s.gpr[in.b]);
        case Op::Divwu: return s.gpr[in.b] != 0;
        case Op::Illegal: case Op::Addi: case Op::Addis: case Op::Addic: case Op::AddicRc: case Op::Subfic:
        case Op::Mulli: case Op::Add: case Op::Addc: case Op::Adde: case Op::Addme: case Op::Addze: case Op::Subf:
        case Op::Subfc: case Op::Subfe: case Op::Subfme: case Op::Subfze: case Op::Neg: case Op::Mullw:
        case Op::Mulhw: case Op::Mulhwu: case Op::AndiRc: case Op::AndisRc: case Op::Ori: case Op::Oris:
        case Op::Xori: case Op::Xoris: case Op::And: case Op::Andc: case Op::Or: case Op::Orc: case Op::Xor:
        case Op::Nand: case Op::Nor: case Op::Eqv: case Op::Extsb: case Op::Extsh: case Op::Cntlzw: case Op::Rlwinm:
        case Op::Rlwnm: case Op::Rlwimi: case Op::Slw: case Op::Srw: case Op::Sraw: case Op::Srawi: case Op::Cmp:
        case Op::Cmpi: case Op::Cmpl: case Op::Cmpli: case Op::B: case Op::Bc: case Op::Bclr: case Op::Bcctr:
        case Op::Mcrf:
        case Op::Crand: case Op::Crandc: case Op::Creqv: case Op::Crnand: case Op::Crnor: case Op::Cror:
        case Op::Crorc: case Op::Crxor: case Op::Mfcr: case Op::Mtcrf: case Op::Mcrxr: case Op::Isel: case Op::Lbz:
        case Op::Lbzu: case Op::Lbzx: case Op::Lbzux: case Op::Lhz: case Op::Lhzu: case Op::Lhzx: case Op::Lhzux:
        case Op::Lha: case Op::Lhau: case Op::Lhax: case Op::Lhaux: case Op::Lwz: case Op::Lwzu: case Op::Lwzx:
        case Op::Lwzux: case Op::Stb: case Op::Stbu: case Op::Stbx: case Op::Stbux: case Op::Sth: case Op::Sthu:
        case Op::Sthx: case Op::Sthux: case Op::Stw: case Op::Stwu: case Op::Stwx: case Op::Stwux: case Op::Lhbrx:
        case Op::Lwbrx: case Op::Sthbrx: case Op::Stwbrx: case Op::Lmw: case Op::Stmw: case Op::Lwarx:
        case Op::StwcxRc: case Op::Sc: case Op::Tw: case Op::Twi: case Op::Mfspr: case Op::Mtspr: case Op::Mfmsr:
        case Op::Mtmsr: case Op::Wrtee: case Op::Wrteei: case Op::Rfi: case Op::Rfci: case Op::Rfdi: case Op::Rfmci:
        case Op::Wait: case Op::Isync: case Op::Msync: case Op::Mbar: case Op::CacheNop: case Op::Dcbz:
        case Op::Tlbwe: case Op::Tlbre: case Op::Tlbsx: case Op::Tlbivax: case Op::Tlbsync: case Op::Efscfsi:
        case Op::Efscfui: case Op::Efscfsf: case Op::Efscfuf: case Op::Efsctsf: case Op::Efsctuf: case Op::Count_:
            break;
    }
    return true;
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

    void shuffle(std::mt19937& random) {
        constexpr auto kEdges = std::to_array<uint32_t>(
            {0, 1, 2, 31, 32, 33, 63, 64, 0x7FFFFFFF, 0x80000000, 0x80000001, ~1u, ~0u, 0xFFFF});
        const auto word = [&]() -> uint32_t {
            switch (random() % 4) {
                case 0: return kEdges[random() % kEdges.size()];
                case 1: return std::bit_cast<uint32_t>(float(int32_t(random())) / float(1u << (random() % 32)));
                default: return uint32_t(random());
            }
        };
        s = {};
        const uint32_t aligned = random() % 4 == 0 ? ~3u : ~0u;  // for what faults if it is not
        for (uint32_t& r : s.gpr) {
            r = word() & aligned;
        }
        s.cr = uint32_t(random());
        s.xer = uint32_t(random()) & (kXerSo | kXerOv | kXerCa);
        s.lr = uint32_t(random());
        s.ctr = random() % 4 == 0 ? 1 : word();
        s.msr = random() % 2 == 0 ? kMsrEe : 0;
        s.reserved = random() % 2 == 0;
    }

    // What is not the same after it; "" if nothing is.
    const char* difference(uint32_t pc, const Insn& in);
};

inline const char* Pair::difference(uint32_t pc, const Insn& in) {
    namespace reg = pcode_register;
    using Evaluator = pcode::Evaluator<LiftedMemory, std::endian::big, reg::kEnd, uint64_t>;
    const auto block = lift(pc, in);
    if (!block) {
        return "it was not lifted";
    }
    if (s.reserved) {  // half the time where it is asked for
        s.reservation = (in.a == 0 ? 0 : s.gpr[in.a]) + s.gpr[in.b];
    }
    const bool compared = ordinary(in, s);
    lifted.s = s;
    lifted.trapped = memory.trapped = false;
    lifted.written.clear();
    memory.written.clear();
    Evaluator p(lifted);
    const auto flags = [](const CpuState& of) {
        std::array<uint32_t, 35> all{};
        for (unsigned n = 0; n < 32; ++n) {
            all[n] = of.cr_bit(n) ? 1 : 0;
        }
        for (unsigned n = 0; n < 3; ++n) {
            all[32 + n] = (of.xer >> (31 - n)) & 1;
        }
        return all;
    };
    const auto flag_register = [](unsigned n) { return reg::flag(n < 32 ? reg::kCr + n : reg::kSo + n - 32); };
    for (unsigned n = 0; n < 32; ++n) {
        p.set(reg::gpr(n), s.gpr[n]);
    }
    p.set(reg::word(reg::kLr), s.lr);
    p.set(reg::word(reg::kCtr), s.ctr);
    for (unsigned n = 0; const uint32_t f : flags(s)) {
        p.set(flag_register(n++), f);
    }
    p.run(*block);

    Interp d{memory, s, pc};
    if (!perform(d, in)) {
        return "the interpreter does not have it";
    }
    const bool misaligned = d.stopped() && !memory.trapped;  // which the P-code does not tell of
    const bool no_quotient = !compared && (in.op == Op::Divw || in.op == Op::Divwu) && !in.has(flag::kRc);
    if (no_quotient) {
        s.gpr[in.d] = uint32_t(p.get(reg::gpr(in.d)));  // it is undefined, but not that it overflows
    } else if (!compared || misaligned) {
        lifted.bytes = memory.bytes;
        return "";
    }
    if (memory.trapped != lifted.trapped) {
        return "whether it traps";
    }
    if (memory.trapped) {
        return "";
    }
    using Flow = Evaluator::Flow;
    const bool went = p.flow != Flow::Next;
    const uint32_t next = p.flow == Flow::Return ? d.next : went ? p.target & ~3u : pc + 4;
    if (d.next != next) {
        return "where it goes";
    }
    if (next != pc + 4 && (p.flow == Flow::Call) != in.has(flag::kLk)) {
        return "whether it calls";
    }
    if (p.flow == Flow::Return && in.op != Op::Bclr) {
        return "whether it returns";
    }
    for (unsigned n = 0; n < 32; ++n) {
        if (p.get(reg::gpr(n)) != s.gpr[n]) {
            return "a register";
        }
    }
    if (p.get(reg::word(reg::kLr)) != s.lr || p.get(reg::word(reg::kCtr)) != s.ctr) {
        return "LR or CTR";
    }
    for (unsigned n = 0; const uint32_t f : flags(s)) {
        if (p.get(flag_register(n)) != f) {
            return n < 32 ? "a bit of CR" : "a bit of XER";
        }
        ++n;
    }
    if (lifted.s.msr != s.msr || lifted.s.reserved != s.reserved ||
        (s.reserved && lifted.s.reservation != s.reservation)) {
        return "the machine's state";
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

}  // namespace sim::e200::test
