// Two or three instructions as one (fuse.h): its P-code against the interpreter running them.
#include <map>
#include <string>
#include <vector>

#include "avr/assembler.h"
#include "avr/fuse.h"
#include "lifted.h"
#include "mctest/test.h"

using namespace sim::avr;
using namespace sim::avr::test;

namespace {

constexpr size_t kOps = size_t(Op::Wdr) + 1;

// Every encoding, by what it is and the register it is about.
struct Encodings {
    std::array<std::array<std::vector<uint16_t>, 32>, kOps> all;
    Encodings() {
        for (uint32_t w = 0; w < 0x10000; w++) {
            const Insn in = decode(uint16_t(w), 0);
            if (has_shared_semantics(in.op)) {
                all[size_t(in.op)][in.rd % 32].push_back(uint16_t(w));
            }
        }
    }
};

struct Fusing {
    std::mt19937 random{20250102};
    Pair pair{random};
    std::map<std::string, size_t> compared{};
    size_t failed = 0;

    // Whether they are fused at all
    bool compare(const std::array<Insn, 3>& in) {
        const auto fused = lift_fused(in);
        if (!fused) {
            return false;
        }
        std::string which;
        std::string text;
        for (size_t k = 0; k < fused->instructions; k++) {
            const std::string one = disassemble(in.at(k), 0x200);
            which += (k == 0 ? "" : " ") + one.substr(0, one.find(' '));
            text += (k == 0 ? "" : "; ") + one;
        }
        compared[which]++;
        pair.shuffle(random);
        uint32_t at = 0x200;
        for (const Insn& each : in) {  // (a skip looks at what it skips)
            const Encoding e = encode(each);
            pair.flash[at++] = e.word;
            pair.flash[at++] = e.next;
            at -= e.words == 1 ? 1 : 0;
        }
        const char* const what = pair.difference(0x200, std::span(in).first(fused->instructions), fused->meaning);
        if (what[0] != '\0' && failed++ < 10) {
            mctest::check(false, text + ": " + what);
        }
        return true;
    }
};

}  // namespace

TEST(what_is_fused_does_what_its_instructions_do) {
    const auto encodings = std::make_unique<Encodings>();
    const auto f = std::make_unique<Fusing>();
    for (uint16_t& w : f->pair.flash) {
        w = uint16_t(f->random());
    }
    const auto any = [&](const std::vector<uint16_t>& of) { return of[f->random() % of.size()]; };
    const auto nop = decode(0, 0);
    for (size_t a = 0; a < kOps; a++) {
        for (size_t b = 0; b < kOps; b++) {
            unsigned rounds = 1000;
            for (unsigned round = 0; round < rounds; round++) {
                const unsigned r = f->random() % 32;
                const auto& first = encodings->all[a][r];
                const auto& second = encodings->all[b][r ^ 1];  // the other half of the word
                if (first.empty() || second.empty()) {
                    continue;
                }
                const auto at = uint16_t(0x100 + f->random() % 0x3000);
                const auto beside = uint16_t(f->random() % 2 == 0 ? at + 1 : at - 1);
                if (f->compare({decode(any(first), at), decode(any(second), beside), nop})) {
                    rounds = 8000;
                }
            }
        }
    }
    // a pointer by way of r0, and a sign
    for (unsigned round = 0; round < 100'000; round++) {
        const unsigned low = 2 * (f->random() % 16);
        const auto mov = uint16_t(0x2C00 | (low << 4));
        for (const Op load : {Op::LdInc, Op::Ldd, Op::LpmInc}) {
            const auto& first = encodings->all[size_t(load)][0];
            const auto& second = encodings->all[size_t(round % 2 == 0 ? load == Op::LpmInc ? Op::Lpm : Op::Ldd : load)][low + 1];
            if (!second.empty()) {
                f->compare({decode(any(first), 0), decode(any(second), 0), decode(mov, 0)});
            }
        }
        if (round % 100 == 0) {
            const unsigned high = low + 1;
            const auto clear = uint16_t(0x2400 | (high << 4) | (high & 0xF) | ((high & 0x10) << 5));
            const unsigned bit = round % 200 == 0 ? 7 : f->random() % 8;
            f->compare({decode(clear, 0), decode(uint16_t(0xFC00 | (low << 4) | bit), 0),
                        decode(uint16_t(0x9400 | (high << 4)), 0)});
        }
    }
    CHECK_EQ(f->failed, size_t{0});
    // (each of these is a case in fuse.h; one that is never made is never tested)
    for (const char* const which :
         {"add adc", "adc adc", "sub sbc", "sbc sbc", "subi sbci", "sbci sbci", "cp cpc", "cpc cpc", "cpi cpc", "and and",
          "or or", "eor eor", "andi andi", "ori ori", "lsr ror", "asr ror", "ror ror", "ld ld", "ldd ldd", "std std", "st st",
          "lpm lpm", "lds lds", "sts sts", "in in", "out out", "or", "ld ld mov", "ldd ldd mov", "lpm lpm mov", "clr sbrc com"}) {
        mctest::check(f->compared[which] >= 20, std::string(which) + ": " + std::to_string(f->compared[which]));
    }
    for (const auto& [which, count] : f->compared) {
        mctest::check(count != 0, which);
    }
}

TEST(what_only_looks_like_one_operation_is_left_alone) {
    const auto fused = [](const Insn& a, const Insn& b) {
        const auto f = lift_fused(std::array{a, b, decode(0, 0)});
        return f ? f->instructions : 0;
    };
    const auto rr = [](Op op, uint8_t rd, uint8_t from) { return Insn{.op = op, .rd = rd, .rr = from}; };
    const auto rk = [](Op op, uint8_t rd, uint16_t k) { return Insn{.op = op, .rd = rd, .k = k}; };
    const auto ldd = [](uint8_t rd, uint8_t pointer, uint16_t k) { return Insn{.op = Op::Ldd, .rd = rd, .rr = pointer, .k = k}; };
    CHECK_EQ(fused(rr(Op::Add, 24, 22), rr(Op::Adc, 25, 23)), size_t{2});
    CHECK_EQ(fused(rr(Op::Add, 24, 22), rr(Op::Adc, 26, 23)), size_t{0});  // not the next register
    CHECK_EQ(fused(rr(Op::Add, 25, 22), rr(Op::Adc, 26, 23)), size_t{0});  // not a word's
    CHECK_EQ(fused(rr(Op::Add, 24, 22), rr(Op::Adc, 25, 24)), size_t{0});  // the first changes what the second adds
    CHECK_EQ(fused(rr(Op::Adc, 24, 22), rr(Op::Add, 25, 23)), size_t{0});
    CHECK_EQ(fused(ldd(24, kY, 1), ldd(25, kY, 2)), size_t{2});
    CHECK_EQ(fused(ldd(24, kY, 1), ldd(25, kY, 3)), size_t{0});
    CHECK_EQ(fused(ldd(24, kY, 1), ldd(25, kZ, 2)), size_t{0});
    CHECK_EQ(fused(ldd(30, kZ, 0), ldd(31, kZ, 1)), size_t{0});  // the first changes where the second reads
    CHECK_EQ(fused(rk(Op::Sts, 25, 0x201), rk(Op::Sts, 24, 0x200)), size_t{2});  // the high byte first, or the low one
    CHECK_EQ(fused(rk(Op::Sts, 24, 0x200), rk(Op::Sts, 25, 0x201)), size_t{2});
    CHECK_EQ(fused(rk(Op::Sts, 25, 0x200), rk(Op::Sts, 24, 0x201)), size_t{0});
    CHECK_EQ(fused(rk(Op::In, 24, kSpl), rk(Op::In, 25, kSph)), size_t{2});
    CHECK_EQ(fused(rk(Op::In, 24, kSph), rk(Op::In, 25, kSreg)), size_t{0});
}
