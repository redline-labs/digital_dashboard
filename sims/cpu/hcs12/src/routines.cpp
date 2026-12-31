#include "hcs12/routines.h"

#include <algorithm>
#include <array>
#include <bit>
#include <memory>
#include <random>
#include <vector>

#include "hcs12/interp.h"

namespace sim::hcs12 {

namespace {

using Varnode = pcode::Varnode;
using OpCode = pcode::OpCode;

Varnode long_in_xd(PcodeDomain& d) {
    return d.copy({pcode::Space::Register, 4, pcode_register::kX});
}
void set_xd(PcodeDomain& d, Varnode v) {
    d.set_place({pcode::Space::Register, 4, pcode_register::kX}, v);
}
// (X:Y is read before B, which is where the result goes)
template <pcode::OpCode kCode>
void shifts_long(PcodeDomain& d) {
    const Varnode high = d.get(Reg::X);
    const Varnode v = d.joined_words(high, d.get(Reg::Y));
    set_xd(d, d.out.make(kCode, 4, {v, d.get(Reg::B)}));
}
void compares(PcodeDomain& d, Varnode with) {
    semantics::sum_flags<4>(d, d.subtract<4>(long_in_xd(d), with));
}

using enum Routine::Takes;
constexpr std::array kRoutines{
    Routine{.name = "compare X:D with the long at Y", .takes = PointerInY,
            .does = [](PcodeDomain& d) { compares(d, d.load<4>(d.get(Reg::Y))); }, .d = true, .flags = true},
    Routine{.name = "compare X:D with a long on the stack, and take it off", .takes = Numbers,
            .does = [](PcodeDomain& d) { compares(d, semantics::pull<4>(d)); }, .d = true, .flags = true},
    Routine{.name = "shift the long X:Y left by B", .takes = ShiftInB, .does = shifts_long<OpCode::IntLeft>, .d = true},
    Routine{.name = "shift the long X:Y right by B", .takes = ShiftInB, .does = shifts_long<OpCode::IntRight>, .d = true},
    Routine{.name = "shift the signed long X:Y right by B", .takes = ShiftInB, .does = shifts_long<OpCode::IntSRight>, .d = true},
    Routine{.name = "extend D to X:D with its sign", .takes = Numbers,
            .does = [](PcodeDomain& d) { set_xd(d, d.sign_extended<4>(d.get(Reg::D))); }, .d = true},
    Routine{.name = "add one to X:D", .takes = Numbers,
            .does = [](PcodeDomain& d) { set_xd(d, d.step<4>(long_in_xd(d), 1)); }, .d = true},
    Routine{.name = "negate the long at X", .takes = PointerInX,
            .does =
                [](PcodeDomain& d) {
                    const Varnode at = d.get(Reg::X);
                    d.store<4>(at, d.out.make(OpCode::IntSub, 4, {d.constant<4>(0), d.load<4>(at)}));
                }},
};

using Bytes = std::array<uint8_t, 0x10000>;

// Where the calls come from here, and what they work on: nothing of a program is there, for it is below the flash.
constexpr uint16_t kCall = 0x0200;
constexpr uint16_t kLong = 0x0300;
constexpr uint16_t kStack = 0x0480;

struct Memory {
    Bytes& bytes;
    uint8_t read(uint16_t a) const { return bytes.at(a); }
    void write(uint16_t a, uint8_t v) { bytes.at(a) = v; }
    uint8_t read8(uint32_t a) const { return bytes.at(uint16_t(a)); }
    void write8(uint32_t a, uint8_t v) { bytes.at(uint16_t(a)) = v; }
    static uint32_t user(uint32_t which, uint32_t, uint32_t) { throw which; }
};

struct Bench {
    std::unique_ptr<Bytes> image = std::make_unique<Bytes>();
    std::unique_ptr<Bytes> bytes = std::make_unique<Bytes>();

    explicit Bench(const ReadByte& read) {
        for (size_t a = 0; a < image->size(); a++) {
            (*image)[a] = read(uint16_t(a));
        }
    }

    // From the call to `back` or until it has run for longer than any that is looked for.
    template <class IsBack>
    bool run(CpuState& s, uint16_t function, uint16_t from, const IsBack& is_back) {
        constexpr unsigned kMostSteps = 400;
        Memory memory{*bytes};
        const Interp d{memory, s};
        semantics::push<2>(d, uint32_t{from});
        s.pc = function;
        for (unsigned k = 0; k < kMostSteps; k++) {
            const Insn in = decode(s.pc, [this](uint16_t a) { return bytes->at(a); });
            s.pc = in.next;
            if (!perform(d, in)) {
                return false;
            }
            if (is_back(s)) {
                return true;
            }
        }
        return false;
    }
};

using Evaluator = pcode::Evaluator<Memory, std::endian::big>;

bool leaves_the_same(const Routine& r, const CpuState& before, const Bytes& memory_before, const CpuState& s, const Bytes& memory) {
    namespace at = pcode_register;
    const auto expected = std::make_unique<Bytes>(memory_before);
    Memory environment{*expected};
    Evaluator p(environment);
    for (const auto& [reg, value] : {std::pair{Reg::X, before.x}, {Reg::D, before.d}, {Reg::Y, before.y}, {Reg::Sp, before.sp}}) {
        p.set(PcodeDomain::place_of(reg), value);
    }
    pcode::Block block;
    PcodeDomain d{block};
    r.does(d);
    p.run(block);
    for (const uint8_t flag : {ccr::kC, ccr::kV, ccr::kZ, ccr::kN}) {
        if (r.flags && (p.get(PcodeDomain::status(flag)) != 0) != s.flag(flag)) {
            return false;
        }
    }
    // What was on the stack below SP is the routine's to change
    const auto differs = [&](size_t from, size_t to) {
        return !std::ranges::equal(std::span(*expected).subspan(from, to - from), std::span(memory).subspan(from, to - from));
    };
    return p.get(PcodeDomain::place_of(Reg::Sp)) == s.sp && p.get(PcodeDomain::place_of(Reg::X)) == s.x &&
           (!r.d || p.get(PcodeDomain::place_of(Reg::D)) == s.d) && !differs(0, kStack - 0x40) && !differs(before.sp, expected->size());
}

}  // namespace

const Routine* routine_at(uint16_t address, const ReadByte& read) {
    std::vector<const Routine*> candidates;
    for (const Routine& r : kRoutines) {
        candidates.push_back(&r);
    }
    Bench bench(read);
    std::mt19937 random(1);
    constexpr std::array<uint32_t, 8> kEdges{0, 1, 0xFFFF, 0x10000, 0x7FFF'FFFF, 0x8000'0000, 0xFFFF'FFFF, 0x8000};
    const auto number = [&] { return random() % 3 == 0 ? kEdges.at(random() % kEdges.size()) : uint32_t(random()); };
    constexpr unsigned kTrials = 200;
    for (unsigned trial = 0; trial < kTrials && !candidates.empty(); trial++) {
        const uint32_t a = number();
        // often the same in one half, or both
        const uint32_t kept = std::array<uint32_t, 4>{0, 0xFFFF, 0xFFFF'0000, 0xFFFF'FFFF}.at(random() % 4);
        const uint32_t b = (a & kept) | (number() & ~kept);
        *bench.bytes = *bench.image;
        CpuState before;
        before.x = uint16_t(a >> 16);
        before.d = uint16_t(a);
        before.y = uint16_t(b);
        before.ccr = uint8_t(ccr::kReset | (random() & 0x2F));
        before.sp = kStack;
        Memory memory{*bench.bytes};
        Interp(memory, before).store<4>(kLong, b);
        Interp(memory, before).store<4>(kStack, b);
        const auto given = Routine::Takes(trial % 4);
        switch (given) {
            case Numbers: break;
            case PointerInX: before.x = kLong; break;
            case PointerInY: before.y = kLong; break;
            case ShiftInB:  // (one that ends soon)
                before.d = uint16_t((before.d & 0xFF00) | (random() % (random() % 2 == 0 ? 34 : 4)));
                break;
        }
        const auto start = std::make_unique<Bytes>(*bench.bytes);

        CpuState s = before;
        const bool came_back = bench.run(s, address, kCall, [](const CpuState& now) { return now.pc == kCall; });
        std::erase_if(candidates, [&](const Routine* r) {
            if (r->takes != Numbers && r->takes != given) {
                return false;  // (nothing that it would be called with)
            }
            return !came_back || !leaves_the_same(*r, before, *start, s, *bench.bytes);
        });
    }
    return candidates.empty() ? nullptr : candidates.front();
}

bool switches_by_bytes(uint16_t address, const ReadByte& read) {
    Bench bench(read);
    constexpr std::array<uint8_t, 7> kTable{5, 0x70, 0x20, 0x31, 0x08, 0xC4, 0x55};
    for (const uint16_t index : std::to_array<uint16_t>({0, 1, 2, 3, 4, 5, 6, 0x80, 0xFF, 0x100, 0x102, 0x8001})) {
        *bench.bytes = *bench.image;
        std::ranges::copy(kTable, bench.bytes->begin() + kCall);
        CpuState s;
        s.sp = kStack;
        s.d = index;
        const uint8_t way = index < kTable[0] ? kTable.at(2u + index) : kTable[1];
        const auto to = uint16_t(kCall + 2 + way);
        if (!bench.run(s, address, kCall, [](const CpuState& now) { return now.pc >= kCall && now.pc < kCall + 0x200; }) ||
            s.pc != to || s.sp != kStack) {
            return false;
        }
    }
    return true;
}

pcode::Block lift_switch(uint16_t table, const ReadByte& read) {
    pcode::Block block;
    PcodeDomain d{block};
    const auto base = uint16_t(table + 2);
    const Varnode index = d.get(Reg::D);
    const Varnode has_none = d.invert(d.test(OpCode::IntLess, index, d.constant<2>(read(table))));
    block.add(OpCode::CBranch, {}, {d.ram(uint16_t(base + read(uint16_t(table + 1))), 1), has_none});
    const Varnode at = block.make(OpCode::IntAdd, 2, {index, d.constant<2>(base)});
    d.jump(block.make(OpCode::IntAdd, 2, {d.widened<2>(d.load<1>(at)), d.constant<2>(base)}));
    return block;
}

}  // namespace sim::hcs12
