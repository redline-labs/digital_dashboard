// Instructions as P-code (lift.h), one and two at a time (fuse.h), against the interpreter.
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>

#include "hcs12/disasm.h"
#include "hcs12/fuse.h"
#include "lifted.h"
#include "mctest/test.h"

using namespace sim::hcs12;
using namespace sim::hcs12::test;

namespace {

using Code = std::array<uint8_t, 8>;

Insn decoded(const Code& code, uint16_t pc = 0) {
    return decode(pc, [&](uint16_t at) { return code.at(uint16_t(at - pc)); });
}

bool has_no_pcode(Op op) {
    return op == Op::Mem || op == Op::Rev || op == Op::Revw || op == Op::Wav || op == Op::Wavr;
}

}  // namespace

TEST(every_encoding_lifts_to_what_the_interpreter_does) {
    std::mt19937 random(20250101);
    const auto pair = std::make_unique<Pair>(random);
    size_t failed = 0;
    std::set<Op> seen;
    for (unsigned opcode = 0; opcode < 0x200; opcode++) {
        for (unsigned round = 0; round < 3000; round++) {
            Code code{};
            for (uint8_t& b : code) {
                b = uint8_t(random());
            }
            code[0] = uint8_t(opcode < 0x100 ? opcode : 0x18);
            code[1] = uint8_t(opcode < 0x100 ? code[1] : opcode);
            const Insn in = decoded(code, uint16_t(random()));
            if (!has_shared_semantics(in.op)) {
                continue;
            }
            pair->shuffle(random);
            seen.insert(in.op);
            const auto block = lift(in);
            const char* const what = block ? pair->difference({&in, 1}, *block) : "it was not lifted";
            if (what[0] != '\0' && failed++ < 10) {
                mctest::check(false, disassemble(in) + ": " + what);
            }
        }
    }
    CHECK_EQ(failed, size_t{0});
    for (unsigned k = 0; k <= unsigned(Op::Bgnd); k++) {
        if (has_shared_semantics(Op(k)) && !seen.contains(Op(k))) {
            mctest::check(false, "operation " + std::to_string(k) + " was not compared");
        }
    }
}

TEST(what_is_the_machines_lifts_to_what_the_decompiler_shows) {
    using sim::pcode::OpCode;
    const auto last = [](const Code& code) { return lift(decoded(code))->ops().back(); };
    CHECK(last({0x0B}).code == OpCode::Return);  // RTI
    const auto shows = [&](const Code& code, UserOp what) {
        const auto op = last(code);
        return op.code == OpCode::CallOther && op.in[0].offset == uint32_t(what);
    };
    CHECK(shows({0x3F}, UserOp::SoftwareInterrupt));
    CHECK(shows({0x18, 0x40}, UserOp::Trap));
    CHECK(shows({0x18, 0x3E}, UserOp::Stop));
    CHECK(shows({0x3E}, UserOp::Wait));
    CHECK(shows({0x00}, UserOp::Background));
    CHECK(shows({0x10, 0xEF}, UserOp::EnableInterrupts));   // CLI
    CHECK(shows({0x14, 0x10}, UserOp::DisableInterrupts));  // SEI
}

TEST(a_far_call_pushes_the_page_too) {
    // The machine's own CALL and RTC are in test_semantics.cpp: three bytes, and back.
    std::mt19937 random(20250103);
    const auto pair = std::make_unique<Pair>(random);
    std::vector<uint16_t> written;
    LiftedMemory memory{{pair->lifted, written}, 0};
    sim::pcode::Evaluator<LiftedMemory, std::endian::big> p(memory);
    const auto sp = pcode_register::word(pcode_register::kSp);
    p.set(sp, 0x2000);
    p.run(*lift(decoded({0x4A, 0x90, 0x00, 0x0E})));  // CALL 9000,E
    CHECK(p.flow == decltype(p)::Flow::Call && p.target == 0x9000 && p.get(sp) == 0x1FFD);
    CHECK(lift(decoded({0x0A}))->ops().back().code == sim::pcode::OpCode::Return);
}

TEST(what_has_no_pcode_says_so) {
    for (unsigned opcode = 0; opcode < 0x200; opcode++) {
        const Insn in = decoded({uint8_t(opcode < 0x100 ? opcode : 0x18), uint8_t(opcode)});
        const bool computed_far = in.op == Op::Call && in.src.mode != Mode::Extended;
        CHECK_EQ(lift(in).has_value(), !has_no_pcode(in.op) && !computed_far);
    }
}

TEST(two_instructions_that_are_one_operation) {
    std::mt19937 random(20250102);
    const auto pair = std::make_unique<Pair>(random);
    std::map<Op, size_t> compared;
    size_t failed = 0;
    const auto compare = [&](const Insn& first, const Insn& second) {
        const auto fused = lift_fused(first, second);
        if (!fused) {
            return;
        }
        compared[first.op]++;
        pair->shuffle(random);
        const std::array<Insn, 2> both{first, second};
        const char* const what = pair->difference(both, *fused);
        if (what[0] != '\0' && failed++ < 10) {
            mctest::check(false, disassemble(first) + "; " + disassemble(second) + ": " + what);
        }
    };
    // Every pair of the first page, with operands that are often side by side
    for (unsigned a = 0; a < 0x100; a++) {
        for (unsigned b = 0; b < 0x100; b++) {
            for (unsigned round = 0; round < 40; round++) {
                Code one{uint8_t(a)};
                Code two{uint8_t(b)};
                for (size_t k = 1; k < one.size(); k++) {
                    one.at(k) = two.at(k) = uint8_t(random());
                }
                const size_t moved = 1 + random() % 3;
                two.at(moved) = uint8_t(two.at(moved) - random() % 2);
                const Insn first = decoded(one, 0x4000);
                compare(first, decoded(two, first.next));
            }
        }
    }
    CHECK_EQ(failed, size_t{0});
    CHECK_EQ(compared.size(), size_t{4});
    for (const Op op : {Op::Adc, Op::Sbc, Op::Rol, Op::Ror}) {
        CHECK(compared[op] >= 40);
    }
}

TEST(two_instructions_that_only_look_like_one_operation) {
    const auto fuses = [](const Code& one, const Code& two) {
        const Insn first = decoded(one, 0x4000);
        return lift_fused(first, decoded(two, first.next)).has_value();
    };
    CHECK(fuses({0xF9, 0x10, 0x01}, {0xB9, 0x10, 0x00}));   // ADCB 1001; ADCA 1000
    CHECK(!fuses({0xF9, 0x10, 0x01}, {0xB9, 0x10, 0x01}));  // the same byte twice
    CHECK(!fuses({0xF9, 0x10, 0x00}, {0xB9, 0x10, 0x01}));  // little endian
    CHECK(!fuses({0xF9, 0x10, 0x01}, {0xB2, 0x10, 0x00}));  // ADCB; SBCA
    CHECK(!fuses({0xB9, 0x10, 0x01}, {0xF9, 0x10, 0x00}));  // ADCA; ADCB
    CHECK(fuses({0xE9, 0x01}, {0xA9, 0x00}));               // 1,X; 0,X
    CHECK(!fuses({0xE9, 0x01}, {0xA9, 0x40}));              // 1,X; 0,Y
    CHECK(!fuses({0xE9, 0x30}, {0xA9, 0x30}));              // 1,X+ twice
    CHECK(!fuses({0xE9, 0xC1}, {0xA9, 0xC0}));              // n,PC: each counts from its own end
    CHECK(fuses({0x55}, {0x45}) && !fuses({0x45}, {0x55}));  // ROLB; ROLA
    CHECK(fuses({0x46}, {0x56}) && !fuses({0x56}, {0x46}));  // RORA; RORB
}
