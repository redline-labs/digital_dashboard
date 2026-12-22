// The inverse of decode(), and a small assembler on top of it: how the tests write programs, there being no AVR code in
// the tree to run.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <vector>

#include "avr/isa.h"

namespace sim::avr {

struct Encoding {
    uint16_t word = 0;
    uint16_t next = 0;
    uint8_t words = 0;  // 0: these operands have no encoding
};

// `in` with the operands decode() gives (I/O operands as data addresses).
Encoding encode(const Insn& in);

class Assembler {
   public:
    using Label = size_t;

    Label label() {
        labels_.push_back(kUnbound);
        return labels_.size() - 1;
    }
    void bind(Label l) {
        labels_.at(l) = uint32_t(words_.size());
    }
    Label here() {
        const Label l = label();
        bind(l);
        return l;
    }
    uint32_t address(Label l) const {
        return labels_.at(l);
    }
    uint32_t pc() const {
        return uint32_t(words_.size());
    }
    // Continue at word `pc`; what is skipped reads as erased flash.
    void org(uint32_t pc) {
        if (pc < words_.size()) {
            throw std::logic_error("avr assembler: org goes backwards");
        }
        words_.resize(pc, 0xFFFF);
    }
    void word(uint16_t w) {
        words_.push_back(w);
    }

    void emit(const Insn& in) {
        const Encoding e = encode(in);
        if (e.words == 0) {
            throw std::logic_error("avr assembler: no encoding for these operands");
        }
        words_.push_back(e.word);
        if (e.words == 2) {
            words_.push_back(e.next);
        }
    }
    // Two registers: Add, Mov, Movw, Mul, Cpse, ...
    void rr(Op op, uint8_t rd, uint8_t rr) {
        emit(Insn{.op = op, .rd = rd, .rr = rr});
    }
    // A register and an immediate, a data address or a displacement: Ldi, Cpi, Adiw, Lds, Sts, In, Out
    void rk(Op op, uint8_t rd, uint16_t k) {
        emit(Insn{.op = op, .rd = rd, .k = k});
    }
    // Through a pointer: LdX, LdInc, StDec, Lpm; Ldd and Std with `k` as the displacement
    void mem(Op op, uint8_t rd, uint8_t pointer, uint16_t k = 0) {
        emit(Insn{.op = op, .rd = rd, .rr = pointer, .k = k});
    }
    void r(Op op, uint8_t rd) {
        emit(Insn{.op = op, .rd = rd});
    }
    // Bld, Bst, Sbrc, Sbrs
    void rb(Op op, uint8_t rd, uint8_t bit) {
        emit(Insn{.op = op, .rd = rd, .bit = bit});
    }
    // Sbi, Cbi, Sbic, Sbis on a data address
    void io(Op op, uint16_t address, uint8_t bit) {
        emit(Insn{.op = op, .bit = bit, .k = address});
    }
    // Bset, Bclr
    void flag(Op op, uint8_t bit) {
        emit(Insn{.op = op, .bit = bit});
    }
    void op(Op op) {
        emit(Insn{.op = op});
    }
    void sei() {
        flag(Op::Bset, 7);
    }
    void cli() {
        flag(Op::Bclr, 7);
    }
    // Rjmp, Rcall, Jmp, Call, or a branch on an SREG bit
    void to(Op op, Label target, uint8_t bit = 0) {
        fixups_.push_back({pc(), op, bit, target});
        words_.push_back(0);
        if (op == Op::Jmp || op == Op::Call) {
            words_.push_back(0);
        }
    }
    void breq(Label l) {
        to(Op::Brbs, l, 1);
    }
    void brne(Label l) {
        to(Op::Brbc, l, 1);
    }

    // The program, branches resolved.
    std::vector<uint16_t> finish();
    // The same as the bytes of a flash image.
    std::vector<uint8_t> image();

   private:
    static constexpr uint32_t kUnbound = ~0u;
    struct Fixup {
        uint32_t at;
        Op op;
        uint8_t bit;
        Label target;
    };
    std::vector<uint16_t> words_;
    std::vector<uint32_t> labels_;
    std::vector<Fixup> fixups_;
};

}  // namespace sim::avr
