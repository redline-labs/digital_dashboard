// The P-code of every instruction (lift.h) against the interpreter: every word there is, with random registers and
// memory. What the interpreter itself computes is test_cpu.cpp's.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "mcore/assembler.h"
#include "mcore/cpu.h"
#include "mcore/decode.h"
#include "mcore/lift.h"
#include "mctest/test.h"

using namespace sim::mcore;

namespace {

// 64 KB, over and over.
struct Memory {
    std::array<uint8_t, 0x10000> bytes{};
    std::vector<uint16_t> written;

    uint8_t read8(uint32_t a) const { return bytes[uint16_t(a)]; }
    void write8(uint32_t a, uint8_t v) {
        bytes[uint16_t(a)] = v;
        written.push_back(uint16_t(a));
    }
};

// What an instruction tells the machine of besides what it does to the CPU.
struct Told {
    enum class What : uint8_t { Nothing, Enable, Disable, Hold };
    What what = What::Nothing;
    uint32_t flags = 0;
    bool operator==(const Told&) const = default;
};

struct InterpretedMemory : Memory {
    Stop pending{};
    Told told;

    static bool pending_completes() { return false; }
    uint32_t read(uint32_t a, unsigned size, uint32_t) const {
        uint32_t v = 0;
        for (unsigned k = 0; k < size; ++k) {
            v = (v << 8) | read8(a + k);
        }
        return v;
    }
    uint32_t read_lit(uint32_t a, uint32_t pc) const { return read(a, 4, pc); }
    void write(uint32_t a, unsigned size, uint32_t v, uint32_t) {
        for (unsigned k = 0; k < size; ++k) {
            write8(a + k, uint8_t(v >> (8 * (size - 1 - k))));
        }
    }
    void register_list(bool) const {}
    static void on_privilege(CpuState&, uint32_t&) { throw "in supervisor mode"; }
    void on_mtcr(CpuState&, uint32_t, uint32_t, uint32_t) const {}
    void on_psr(CpuState&, bool set, uint32_t flags, uint32_t) {
        if (flags != 0) {
            told = {set ? Told::What::Enable : Told::What::Disable, flags};
        }
    }
    void on_idly4(uint32_t) { told = {Told::What::Hold, 0}; }
};

// What a user operation does, on a CPU of its own.
struct LiftedMemory : Memory {
    CpuState s;
    Told told;

    uint32_t user(uint32_t which, uint32_t a, uint32_t b) {
        InterpretedMemory none;
        Interp<false, InterpretedMemory> d{none, s, 0};
        switch (UserOp(which)) {
            case UserOp::ReadPsr: return s.read_psr();
            case UserOp::WritePsr: d.set_control_register(control::kPsr, a); return 0;
            case UserOp::ReadControl: return d.control_register(a);
            case UserOp::WriteControl: d.set_control_register(a, b); return 0;
            case UserOp::SelectRegisters: s.select_file(a != 0); return 0;
            case UserOp::Enable: told = {Told::What::Enable, a}; return 0;
            case UserOp::Disable: told = {Told::What::Disable, a}; return 0;
            case UserOp::HoldInterrupts: told = {Told::What::Hold, 0}; return 0;
            case UserOp::ReverseBits: return d.reversed_bits(a);
            case UserOp::Trap: case UserOp::Breakpoint: case UserOp::Stop: case UserOp::Wait: case UserOp::Doze:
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

    void shuffle(std::mt19937& random) {
        constexpr auto kEdges = std::to_array<uint32_t>(
            {0, 1, 2, 31, 32, 33, 63, 64, 0x7FFFFFFF, 0x80000000, 0x80000001, ~1u, ~0u, 0xFFFF, 0x00FF00FF});
        s = {};
        s.write_psr((uint32_t(random()) & psr::kWritable) | psr::kS);
        for (auto* const file : {&s.r, &s.alternate}) {
            for (uint32_t& r : *file) {
                r = random() % 3 == 0 ? kEdges[random() % kEdges.size()] : uint32_t(random());
            }
        }
        for (uint32_t& r : s.cr) {
            r = uint32_t(random());
        }
    }

    // What is not the same after it; "" if nothing is.
    const char* difference(uint32_t pc, const Insn& in, bool literal_known);
};

const char* Pair::difference(uint32_t pc, const Insn& in, bool literal_known) {
    namespace reg = pcode_register;
    using Evaluator = sim::pcode::Evaluator<LiftedMemory, std::endian::big, reg::kEnd, uint64_t>;
    const bool has_literal = in.op == Op::Lrw || in.op == Op::Jmpi || in.op == Op::Jsri;
    const auto block =
        lift(pc, in, has_literal && literal_known ? std::optional(memory.read_lit(in.imm, pc)) : std::nullopt);
    if (!block) {
        return "it was not lifted";
    }
    lifted.s = s;
    lifted.told = memory.told = {};
    lifted.written.clear();
    memory.written.clear();
    Interp<false, InterpretedMemory> d{memory, s, pc};
    Evaluator p(lifted);
    for (unsigned n = 0; n < kRegisters; ++n) {
        p.set(reg::gpr(n), s.r[n]);
    }
    p.set(reg::kCondition, s.c);

    const uint32_t af_before = s.af;
    if (!perform(d, in)) {
        return "the interpreter does not have it";
    }
    if (d.stop.kind == StopKind::DivideByZero) {
        return "";  // which the P-code does not tell of
    }
    p.run(*block);

    // (a br to itself stops the interpreter, and goes there; that bit 0 of a target does not count, the P-code leaves
    // out)
    const uint32_t next = d.stop.kind == StopKind::Halt ? pc : d.next;
    using Flow = Evaluator::Flow;
    if (p.flow != Flow::Return && (next & ~1u) != (p.flow == Flow::Next ? pc + kInstructionSize : p.target & ~1u)) {
        return "where it goes";
    }
    const bool calls = in.op == Op::Jsr || in.op == Op::Jsri || in.op == Op::Bsr;
    if (calls != (p.flow == Flow::Call)) {
        return "whether it calls";
    }
    if ((in.op == Op::Jmp && in.x == kLinkRegister) != (p.flow == Flow::Return)) {
        return "whether it returns";
    }
    // Where the instruction changes the file, the P-code only says so, and its registers are still those of before.
    const auto& file = s.af == af_before ? s.r : s.alternate;
    for (unsigned n = 0; n < kRegisters; ++n) {
        if (p.get(reg::gpr(n)) != file[n]) {
            return "a register";
        }
    }
    if (p.get(reg::kCondition) != s.c) {
        return "C";
    }
    if (lifted.s.af != s.af || lifted.s.psr != s.psr || lifted.s.cr != s.cr || lifted.told != memory.told) {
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

}  // namespace

TEST(every_word_lifts_to_what_the_interpreter_does) {
    std::mt19937 random(20270101);
    const auto pair = std::make_unique<Pair>(random);
    size_t failed = 0;
    std::array<bool, size_t(Op::Count_)> seen{};
    for (uint32_t word = 0; word < 0x10000; ++word) {
        for (uint32_t round = 0; round < 24; ++round) {
            const auto pc = uint32_t(random()) & ~1u;
            const Insn in = decode(uint16_t(word), pc);
            if (!has_shared_semantics(in.op)) {
                break;
            }
            seen[size_t(in.op)] = true;
            pair->shuffle(random);
            const char* const what = pair->difference(pc, in, round % 2 == 0);
            if (what[0] != '\0' && failed++ < 10) {
                mctest::check(false, disassemble(uint16_t(word), pc) + ": " + what);
            }
        }
    }
    CHECK_EQ(failed, size_t{0});
    for (size_t op = 0; op < seen.size(); ++op) {
        mctest::check(seen[op] == has_shared_semantics(Op(op)), std::string(op_name(Op(op))) + " was not tried");
    }
}

TEST(what_is_the_machines_lifts_to_what_the_decompiler_shows) {
    using sim::pcode::OpCode;
    const auto last = [](uint16_t word) { return lift(0x1000, decode(word, 0x1000))->ops().back().code; };
    CHECK(last(encode::rte()) == OpCode::Return);
    CHECK(last(encode::rfi()) == OpCode::Return);
    CHECK(last(encode::trap(1)) == OpCode::CallInd);
    for (const uint16_t word : {encode::bkpt(), encode::stop(), encode::wait(), encode::doze(), encode::idly4()}) {
        CHECK(last(word) == OpCode::CallOther);
    }
    CHECK(!lift(0x1000, decode(0x0010, 0x1000)).has_value());
}
