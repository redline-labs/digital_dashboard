// What the ARM and Thumb decoders share: bit-field extraction, the immediate expansions, and the encodings whose low
// 28 bits are the same in both instruction sets (the coprocessor space, which carries the VFP, and Advanced SIMD in
// its ARM form; a Thumb SIMD encoding is rewritten into the ARM one before decoding).
#pragma once

#include <cstdint>

#include "armv7/isa.h"

namespace sim::armv7::detail {

// Bits [hi:lo] of `w`.
constexpr uint32_t bits(uint32_t w, unsigned hi, unsigned lo) {
    return (w >> lo) & ((uint32_t(2) << (hi - lo)) - 1);
}
constexpr bool bit(uint32_t w, unsigned n) {
    return ((w >> n) & 1) != 0;
}
// A field narrow enough for an Insn byte (register numbers, shift amounts, sizes): every caller passes at most 8 bits.
constexpr uint8_t byte(uint32_t w, unsigned hi, unsigned lo) {
    return static_cast<uint8_t>(bits(w, hi, lo));
}
constexpr uint8_t byte(uint32_t v) {
    return static_cast<uint8_t>(v);
}

constexpr uint32_t ror32(uint32_t v, unsigned n) {
    n &= 31;
    return n == 0 ? v : (v >> n) | (v << (32 - n));
}

// DecodeImmShift: the shift an imm5 field and a type field name (LSR/ASR #0 mean 32, ROR #0 is RRX).
inline void set_imm_shift(Insn& in, uint32_t type, uint32_t imm5) {
    switch (type) {
        case 0:
            in.shift_type = kLsl;
            in.shift_n = byte(imm5);
            break;
        case 1:
        case 2:
            in.shift_type = type == 1 ? kLsr : kAsr;
            in.shift_n = byte(imm5 == 0 ? 32 : imm5);
            break;
        default:
            if (imm5 == 0) {
                in.shift_type = kRrx;
                in.shift_n = 1;
            } else {
                in.shift_type = kRor;
                in.shift_n = byte(imm5);
            }
            break;
    }
}

// ARMExpandImm_C: an 8-bit value rotated right by twice a 4-bit field. A rotation sets the carry to bit 31.
inline void set_arm_imm(Insn& in, uint32_t imm12) {
    const unsigned rot = 2 * bits(imm12, 11, 8);
    in.imm = ror32(bits(imm12, 7, 0), rot);
    in.flags |= flag::kImm;
    if (rot != 0) {
        in.flags |= flag::kImmCarry;
    }
}

Insn undefined(uint32_t word);

// The coprocessor space as ARM encodes it in bits 27:0 (Thumb's is the same with 111x in place of the condition):
// LDC/STC/MCRR/MRRC/CDP/MCR/MRC, which for coprocessors 10 and 11 are the VFP. `thumb` sets flag::kThumb.
Insn decode_coproc(uint32_t word, bool thumb);
// Advanced SIMD data processing, ARM form (1111 001U ...).
Insn decode_neon_dp(uint32_t word);
// Advanced SIMD element and structure loads and stores, ARM form (1111 0100 xxx0 ...).
Insn decode_neon_ldst(uint32_t word);

}  // namespace sim::armv7::detail
