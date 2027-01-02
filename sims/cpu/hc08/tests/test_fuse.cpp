// Several instructions as one (fuse.h): its P-code against the interpreter running them.
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "hc08/disasm.h"
#include "hc08/fuse.h"
#include "lifted.h"
#include "mctest/test.h"

using namespace sim::hc08;
using namespace sim::hc08::test;

namespace {

using Base = fuse::Place::Base;
using Window = std::array<Insn, fuse::kLongest>;

// The code of a word operation, for a word at a place: its bytes are offset 0 (the high one) and 1.
struct Writer {
    std::vector<Insn> code{};
    int pushed = 0;
    bool stack_in_index = false;
    int index_above = 0;

    void add(Op op, Mode mode = Mode::Inh, uint8_t length = 1, uint8_t b0 = 0, uint8_t b1 = 0) {
        code.push_back({.op = op, .mode = mode, .length = length, .b = {b0, b1, 0}});
        pushed += op == Op::Psha || op == Op::Pshx ? 1 : 0;
        if (op == Op::Tsx) {
            stack_in_index = true;
            index_above = 1 - pushed;
        }
    }
    void number(Op op, uint8_t n) { add(op, Mode::Imm, 2, n); }
    void at(Op op, fuse::Place p) {
        if (p.base == Base::Stack && stack_in_index) {
            p = {Base::Index, uint16_t(p.offset - index_above)};
        } else if (p.base == Base::Stack) {
            p.offset = uint16_t(p.offset + pushed);
        }
        const bool wide = p.offset > 0xFF;
        const auto b0 = uint8_t(wide ? p.offset >> 8 : p.offset);
        const auto b1 = uint8_t(wide ? p.offset : 0);
        switch (p.base) {
            case Base::Zero: add(op, wide ? Mode::Ext : Mode::Dir, wide ? 3 : 2, b0, b1); break;
            case Base::Index:
                add(op, p.offset == 0 ? Mode::Ix : wide ? Mode::Ix2 : Mode::Ix1, p.offset == 0 ? 1 : wide ? 3 : 2, b0, b1);
                break;
            case Base::Stack: add(op, wide ? Mode::Sp2 : Mode::Sp1, wide ? 4 : 3, b0, b1); break;
        }
    }
    void over_next(Op op) { add(op, Mode::Rel, 2, 0); }
    void bind() { code.at(code.size() - 2).b[0] = code.back().length; }  // the branch before the last goes over it
};

struct Fusing {
    std::mt19937 random{20250103};
    Pair pair{random};
    std::map<std::string, size_t> compared{};
    size_t failed = 0;

    unsigned below(unsigned n) { return unsigned(random() % n); }
    bool coin() { return below(2) == 0; }
    // What the three bases reach does not overlap; two words at the same base can.
    fuse::Place place() {
        const auto base = Base(below(3));
        return {base, uint16_t(base == Base::Zero ? below(3) == 0 ? 0xFC + below(6) : below(0x1000)
                               : below(4) == 0    ? 0xFC + below(6) : 1 + below(8))};
    }

    size_t compare(const std::vector<Insn>& code) {
        Window in{};
        std::copy_n(code.begin(), std::min(code.size(), in.size()), in.begin());
        const auto fused = lift_fused(in);
        if (!fused) {
            return 0;
        }
        std::string which;
        std::string text;
        for (const Insn& each : std::span(in).first(fused->instructions)) {
            const std::string one = disassemble(each, 0x200);
            which += (which.empty() ? "" : " ") + one.substr(0, one.find(' '));
            text += (text.empty() ? "" : "; ") + one;
        }
        compared[which]++;
        pair.shuffle(random);
        pair.s.hx = uint16_t(0x8000 | (pair.s.hx & 0x3FFF));
        pair.s.sp = uint16_t(0x4000 | (pair.s.sp & 0x1FFF) | 8);
        if (coin()) {  // a word in memory at the edge of a byte
            const uint16_t at = fuse_address(in);
            pair.bytes[at] = pair.lifted[at] = coin() ? 0 : 0xFF;
        }
        const char* const what = pair.difference(0x200, std::span(in).first(fused->instructions), fused->meaning);
        if (what[0] != '\0' && failed++ < 10) {
            mctest::check(false, text + ": " + what);
        }
        return fused->instructions;
    }
    uint16_t fuse_address(const Window& in) const {
        const auto p = fuse::place_of(in[0]);
        const uint16_t base = !p || p->base == Base::Zero ? 0 : p->base == Base::Index ? pair.s.hx : pair.s.sp;
        return uint16_t(base + (p ? p->offset : 0));
    }

    // As it is, and with something about it changed, which it has to be right about or leave alone.
    void check(const std::vector<Insn>& code, bool all = true) {
        const size_t count = compare(code);
        if (all) {
            mctest::check(count == code.size(), disassemble(code.front(), 0) + ": " + std::to_string(count) + " of " +
                                                    std::to_string(code.size()) + " were fused");
        }
        std::vector<Insn> other = code;
        Insn& changed = other.at(below(unsigned(other.size())));
        switch (below(4)) {
            case 0: changed.b[0] = uint8_t(changed.b[0] + 1 + below(3)); break;
            case 1: changed = code.at(below(unsigned(code.size()))); break;
            case 2: other.erase(other.begin() + below(unsigned(other.size()))); break;
            case 3: std::swap(changed, other.front()); break;
        }
        other.push_back({.op = Op::Tsx, .mode = Mode::Inh});
        compare(other);
    }

    void operand(Writer& w, Op op, const std::optional<fuse::Place>& p, unsigned half, uint16_t n) {
        if (p) {
            w.at(op, {p->base, uint16_t(p->offset + half)});
        } else {
            w.number(op, uint8_t(half == 0 ? n >> 8 : n));
        }
    }
    std::optional<fuse::Place> place_or_number() { return below(3) == 0 ? std::nullopt : std::optional(place()); }

    void arithmetic() {
        Writer w;
        const auto a = place_or_number();
        const auto b = place_or_number();
        const auto n = uint16_t(coin() ? random() : random() & 0xFF);
        const auto m = uint16_t(coin() ? random() : random() & 0xFF);
        const unsigned adds = below(2);
        const unsigned to = below(4);  // memory, X:A, H:X, nowhere
        const unsigned from = below(3);  // a word, X:A, or a byte
        const auto low = [](const fuse::Place& p) { return fuse::Place{p.base, uint16_t(p.offset + 1)}; };
        if (from != 1 && (from == 0 || coin())) {
            operand(w, Op::Lda, a, 1, n);
        }
        operand(w, adds != 0 ? Op::Add : to == 3 && coin() ? Op::Cmp : Op::Sub, b, 1, m);
        fuse::Place result = place();
        const auto same = [&](const std::optional<fuse::Place>& p) {
            return p && p->base == result.base && p->offset == result.offset + 1;
        };
        while (same(a) || same(b)) {  // (away from the one can be onto the other)
            result.offset = uint16_t(result.offset + 4);
        }
        const auto tsx = [&] {
            const bool index = (from == 0 && a && a->base == Base::Index) || (b && b->base == Base::Index) ||
                               (to == 0 && result.base == Base::Index) || from == 1 || w.stack_in_index;
            if (!index && below(4) == 0) {
                w.add(Op::Tsx);
            }
        };
        tsx();
        if (to == 0) {
            w.at(Op::Sta, low(result));
        } else if (to != 3) {
            w.add(Op::Psha);
        }
        if (to != 3) {
            tsx();
        }
        if (from == 0) {
            operand(w, Op::Lda, a, 0, n);
        } else if (from == 1) {
            w.add(Op::Txa);
        } else {
            w.add(Op::Clr, Mode::InhA);
        }
        operand(w, adds != 0 ? Op::Adc : Op::Sbc, b, 0, m);
        if (to == 0) {
            w.at(Op::Sta, result);
        } else if (to == 1) {
            w.add(Op::Tax);
            w.add(Op::Pula);
        } else if (to == 2) {
            w.add(Op::Psha);
            w.add(Op::Pulh);
            w.add(Op::Pulx);
        }
        check(w.code);
    }

    void moves() {
        const fuse::Place p = place();
        const fuse::Place low{p.base, uint16_t(p.offset + 1)};
        const bool high_in_x = coin();
        const Op high_op = high_in_x ? Op::Ldx : Op::Lda;
        const Op low_op = high_in_x ? Op::Lda : Op::Ldx;
        Writer load;
        if (coin()) {
            load.at(high_op, p);
            load.at(low_op, low);
        } else {
            load.at(low_op, low);
            load.at(high_op, p);
        }
        const bool changes = p.base == Base::Index && load.code[0].op == Op::Ldx;
        if (high_in_x ? coin() : below(4) != 0) {
            load.add(high_in_x ? Op::Pshx : Op::Psha);
            load.add(Op::Pulh);
            if (high_in_x) {
                load.add(Op::Tax);
            }
        }
        check(load.code, !changes);
        Writer store;
        const bool high_first = coin();
        store.at(high_in_x ? Op::Stx : Op::Sta, high_first ? p : low);
        store.at(high_in_x ? Op::Sta : Op::Stx, high_first ? low : p);
        check(store.code);
        Writer index;
        index.add(high_in_x ? Op::Pshx : Op::Psha);
        index.add(Op::Pulh);
        if (high_in_x) {
            index.add(Op::Tax);
        }
        check(index.code);
    }

    void steps() {
        const fuse::Place p = place();
        const fuse::Place low{p.base, uint16_t(p.offset + 1)};
        Writer up;
        up.at(Op::Inc, low);
        up.over_next(Op::Bne);
        up.at(Op::Inc, p);
        up.bind();
        check(up.code);
        Writer down;
        const bool loaded = p.base != Base::Index && coin();
        if (loaded) {
            down.at(Op::Lda, p);
            down.at(Op::Ldx, low);
            down.add(Op::Psha);
            down.add(Op::Pulh);
            down.pushed = 0;
        } else {
            down.at(Op::Tst, low);
        }
        down.over_next(Op::Bne);
        down.at(Op::Dec, p);
        down.bind();
        down.at(Op::Dec, low);
        check(down.code);
        const bool adds = coin();
        Writer byte;
        operand(byte, adds ? Op::Add : Op::Sub, place_or_number(), 0, uint16_t(random()));
        byte.over_next(Op::Bcc);
        byte.add(adds ? Op::Inc : Op::Dec, Mode::InhX);
        byte.bind();
        check(byte.code);
        Writer test;
        const bool high_first = coin();
        test.at(Op::Lda, high_first ? p : low);
        test.at(Op::Ora, high_first ? low : p);
        check(test.code);
    }

    void in_registers() {
        Writer negate;
        negate.add(Op::Com, Mode::InhX);
        negate.add(Op::Neg, Mode::InhA);
        negate.over_next(Op::Bcs);
        negate.add(Op::Inc, Mode::InhX);
        negate.bind();
        check(negate.code);
        const Mode first = coin() ? Mode::InhA : Mode::InhX;
        const Mode second = first == Mode::InhA ? Mode::InhX : Mode::InhA;
        Writer shift;
        const unsigned which = below(3);
        shift.add(which == 0 ? Op::Lsl : which == 1 ? Op::Lsr : Op::Asr, first);
        shift.add(which == 0 ? Op::Rol : Op::Ror, second);
        check(shift.code);
    }
};

}  // namespace

TEST(what_is_fused_does_what_its_instructions_do) {
    const auto f = std::make_unique<Fusing>();
    for (unsigned round = 0; round < 60'000 && f->failed < 10; round++) {
        f->arithmetic();
        f->moves();
        f->steps();
        f->in_registers();
    }
    CHECK_EQ(f->failed, size_t{0});
}

TEST(what_only_looks_like_one_operation_is_left_alone) {
    const auto fused = [](std::initializer_list<uint8_t> bytes) {
        std::vector<uint8_t> code(bytes);
        code.resize(64, 0x9D);
        Window in{};
        uint16_t pc = 0;
        for (Insn& each : in) {
            each = decode(pc, [&](uint16_t a) { return code.at(a); });
            pc = uint16_t(pc + each.length);
        }
        const auto f = lift_fused(in);
        return f ? f->instructions : 0;
    };
    CHECK_EQ(fused({0xB6, 0x80, 0xBE, 0x81}), size_t{2});              // LDA 80; LDX 81
    CHECK_EQ(fused({0xB6, 0x80, 0xBE, 0x82}), size_t{0});              // no word
    CHECK_EQ(fused({0xB6, 0xFF, 0xCE, 0x01, 0x00}), size_t{2});        // from page zero into the next
    CHECK_EQ(fused({0xB6, 0x80, 0xEE, 0x81}), size_t{0});              // LDX 81,X is somewhere else
    CHECK_EQ(fused({0xF6, 0xEE, 0x01}), size_t{2});                    // LDA ,X; LDX 1,X
    CHECK_EQ(fused({0xEE, 0x01, 0xF6}), size_t{0});                    // the first changes where the second reads
    CHECK_EQ(fused({0xF6, 0xEE, 0x01, 0x87, 0x8A}), size_t{4});        // and on into H:X
    CHECK_EQ(fused({0xFE, 0xE6, 0x01, 0x87, 0x8A}), size_t{0});
    CHECK_EQ(fused({0x3C, 0x81, 0x26, 0x02, 0x3C, 0x80}), size_t{3});  // INC 81; BNE over; INC 80
    CHECK_EQ(fused({0x3C, 0x81, 0x26, 0x04, 0x3C, 0x80}), size_t{0});  // it goes further
    CHECK_EQ(fused({0x3C, 0x80, 0x26, 0x02, 0x3C, 0x81}), size_t{0});  // the high byte first
    CHECK_EQ(fused({0xB0, 0x81, 0x24, 0x01, 0x5A}), size_t{3});        // SUB 81; BCC over; DECX
    CHECK_EQ(fused({0xB0, 0x81, 0x24, 0x01, 0x5C}), size_t{0});
    // SUB 2,SP; PSHA; CLRA; SBC 1,SP; PSHA; PULH; PULX: the last reads what was just pushed
    CHECK_EQ(fused({0x9E, 0xE0, 2, 0x87, 0x4F, 0x9E, 0xE2, 1, 0x87, 0x8A, 0x88}), size_t{0});
    CHECK_EQ(fused({0x9E, 0xE0, 2, 0x87, 0x4F, 0x9E, 0xE2, 2, 0x87, 0x8A, 0x88}), size_t{7});
    CHECK_EQ(fused({0x48, 0x59}), size_t{2});  // LSLA; ROLX
    CHECK_EQ(fused({0x48, 0x49}), size_t{0});  // LSLA; ROLA: a byte, twice
    CHECK_EQ(fused({0x54, 0x56}), size_t{0});  // LSRX; RORX
    // LDA ,X; LDX 1,X; PSHA; PULH; BNE over; DEC ,X; DEC 1,X: these are at the new H:X
    CHECK_EQ(fused({0xF6, 0xEE, 1, 0x87, 0x8A, 0x26, 1, 0x7A, 0x6A, 1}), size_t{4});
    // ADD 4,SP; TSX; STA 5,X; TXA; ADC 2,X; STA 4,X: X is the stack's by then
    CHECK_EQ(fused({0x9E, 0xEB, 4, 0x95, 0xE7, 5, 0x9F, 0xE9, 2, 0xE7, 4}), size_t{0});
    // LDA 81; ADD #1; STA 91; LDA 80; ADC #0; STA 90
    CHECK_EQ(fused({0xB6, 0x81, 0xAB, 1, 0xB7, 0x91, 0xB6, 0x80, 0xA9, 0, 0xB7, 0x90}), size_t{6});
    CHECK_EQ(fused({0xB6, 0x81, 0xAB, 1, 0xB7, 0x91, 0xB6, 0x80, 0xA9, 0, 0xB7, 0x92}), size_t{0});  // two results
    CHECK_EQ(fused({0xB6, 0x81, 0xAB, 1, 0xB7, 0x80, 0xB6, 0x80, 0xA9, 0, 0xB7, 0x7F}), size_t{0});  // over its own high byte
    CHECK_EQ(fused({0xB6, 0x81, 0xAB, 1, 0xB7, 0x91, 0xB6, 0x80, 0xA2, 0, 0xB7, 0x90}), size_t{0});  // SBC
}
