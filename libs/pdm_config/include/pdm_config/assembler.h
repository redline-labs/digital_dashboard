// SPDX-License-Identifier: GPL-3.0-or-later
//
// The few HC08 instructions a compiled operation uses, with forward labels.
// constexpr: the routines are checked by the compiler.
#ifndef PDM_CONFIG_ASSEMBLER_H
#define PDM_CONFIG_ASSEMBLER_H

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <utility>
#include <vector>

namespace pdm_config
{

class Assembler
{
public:
    // A place further on, to branch to before it is known.
    class Label
    {
        friend class Assembler;
        std::vector<size_t> uses_;
    };

    constexpr void bind(Label& label)
    {
        for (const size_t use : label.uses_)
        {
            const size_t distance = code_.size() - (use + 1);
            if (distance > 127)
            {
                throw std::logic_error("a branch is out of reach");
            }
            code_[use] = static_cast<uint8_t>(distance);
        }
        label.uses_.clear();
    }

    constexpr std::vector<uint8_t> take()
    {
        return std::move(code_);
    }

    // Immediate.
    constexpr void lda(uint8_t value) { put({ 0xA6, value }); }
    constexpr void ldx(uint8_t value) { put({ 0xAE, value }); }
    constexpr void cmp(uint8_t value) { put({ 0xA1, value }); }
    constexpr void and_(uint8_t value) { put({ 0xA4, value }); }
    constexpr void bit(uint8_t value) { put({ 0xA5, value }); }
    constexpr void ldhx(uint16_t value) { put({ 0x45, high(value), low(value) }); }
    constexpr void mov(uint8_t value, uint8_t to) { put({ 0x6E, value, to }); }

    // Zero page.
    constexpr void lda_zp(uint8_t at) { put({ 0xB6, at }); }
    constexpr void sta_zp(uint8_t at) { put({ 0xB7, at }); }
    constexpr void clr_zp(uint8_t at) { put({ 0x3F, at }); }
    constexpr void tst_zp(uint8_t at) { put({ 0x3D, at }); }
    constexpr void inc_zp(uint8_t at) { put({ 0x3C, at }); }
    constexpr void dec_zp(uint8_t at) { put({ 0x3A, at }); }
    constexpr void ldhx_zp(uint8_t at) { put({ 0x55, at }); }
    constexpr void sthx_zp(uint8_t at) { put({ 0x35, at }); }
    constexpr void bset(int bit, uint8_t at) { put({ bit_opcode(0x10, bit), at }); }
    constexpr void bclr(int bit, uint8_t at) { put({ bit_opcode(0x11, bit), at }); }

    // Indexed by H:X.
    constexpr void lda_x() { put({ 0xF6 }); }
    constexpr void sta_x() { put({ 0xF7 }); }
    constexpr void tst_x() { put({ 0x7D }); }
    constexpr void lda_x(uint8_t offset) { put({ 0xE6, offset }); }
    constexpr void sta_x(uint8_t offset) { put({ 0xE7, offset }); }
    constexpr void clr_x(uint8_t offset) { put({ 0x6F, offset }); }
    constexpr void tst_x(uint8_t offset) { put({ 0x6D, offset }); }
    constexpr void lda_x16(uint16_t offset) { put({ 0xD6, high(offset), low(offset) }); }
    constexpr void sta_x16(uint16_t offset) { put({ 0xD7, high(offset), low(offset) }); }
    constexpr void ldx_x16(uint16_t offset) { put({ 0xDE, high(offset), low(offset) }); }

    constexpr void clra() { put({ 0x4F }); }
    constexpr void div() { put({ 0x52 }); }
    constexpr void psha() { put({ 0x87 }); }
    constexpr void pshx() { put({ 0x89 }); }
    constexpr void pulh() { put({ 0x8A }); }
    constexpr void tsx() { put({ 0x95 }); }
    constexpr void rts() { put({ 0x81 }); }

    constexpr void bra(Label& to) { branch({ 0x20 }, to); }
    constexpr void beq(Label& to) { branch({ 0x27 }, to); }
    constexpr void bne(Label& to) { branch({ 0x26 }, to); }
    constexpr void bcc(Label& to) { branch({ 0x24 }, to); } // also >=, unsigned
    constexpr void bcs(Label& to) { branch({ 0x25 }, to); } // also <, unsigned
    constexpr void bpl(Label& to) { branch({ 0x2A }, to); }
    constexpr void cbeqa(uint8_t value, Label& to) { branch({ 0x41, value }, to); }
    constexpr void brset(int bit, uint8_t at, Label& to) { branch({ bit_opcode(0x00, bit), at }, to); }
    constexpr void brclr(int bit, uint8_t at, Label& to) { branch({ bit_opcode(0x01, bit), at }, to); }

private:
    static constexpr uint8_t high(uint16_t value)
    {
        return static_cast<uint8_t>(value >> 8);
    }
    static constexpr uint8_t low(uint16_t value)
    {
        return static_cast<uint8_t>(value);
    }
    static constexpr uint8_t bit_opcode(int base, int bit)
    {
        return static_cast<uint8_t>(base + 2 * bit);
    }

    constexpr void put(std::initializer_list<uint8_t> bytes)
    {
        code_.insert(code_.end(), bytes);
    }
    constexpr void branch(std::initializer_list<uint8_t> opcode, Label& to)
    {
        put(opcode);
        to.uses_.push_back(code_.size());
        code_.push_back(0);
    }

    std::vector<uint8_t> code_;
};

} // namespace pdm_config

#endif // PDM_CONFIG_ASSEMBLER_H
