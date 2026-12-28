// The two programs the XC2331D's ROM bootloader is given, assembled at compile time: Infineon's example loader, and a
// server that reads memory. There is no flash erase or program command in either.
//
// Encodings: C166S V2 User Manual V1.7. Registers: XC2300D User's Manual V1.1, ch. 9, 11.5.2 and 19.
//
// The ROM leaves U0C0 receiving on P10.12, DPP0 at the PSRAM, DPP1 at the USIC, and in the registers
//   R0 PSR   R1 PSCR   R2 RBUF   R3 4000h (the receive flag, RIF)   R10 0020h, where the second program goes
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>

namespace blackbox_flash_dump {

inline constexpr size_t kStage1Size = 32;        // what the ROM takes, at E0'0000
inline constexpr uint16_t kStage2Base = 0x0020;  // E0'0020
inline constexpr size_t kStage2Size = 0xE0;

inline constexpr uint8_t kReady = 0x4B;    // 'K', once the server runs
inline constexpr uint8_t kReadCommand = 0x52;  // 'R' segment offset:16 words:16, low bytes first

namespace detail {

enum class Label : uint8_t {
    Main, Wait, Command, Loop, TransmitOn, Delay, GetWord, PutWord, Put, Echo, NoEcho, Take, Get, Count
};
enum class Condition : uint8_t { Always = 0x0, NotZero = 0x3 };

// Just the instructions the two programs use. What does not fit throws, which at compile time is an error.
template <size_t Size>
class Assembler {
   public:
    constexpr void raw(std::initializer_list<uint8_t> bytes) {
        for (const uint8_t b : bytes) {
            code_.at(at_++) = b;
        }
    }
    constexpr void label(Label l) {
        labels_.at(size_t(l)) = at_;
    }
    constexpr void mov_imm(uint8_t r, uint16_t v) {  // MOV Rr, #v
        raw({0xE6, uint8_t(0xF0 | r), low(v), high(v)});
    }
    constexpr void store(uint16_t address, uint8_t r) {  // MOV address, Rr
        raw({0xF6, uint8_t(0xF0 | r), low(address), high(address)});
    }
    constexpr void mov(uint8_t to, uint8_t from) {
        raw({0xF0, pair(to, from)});
    }
    constexpr void load(uint8_t to, uint8_t pointer) {  // MOV Rt, [Rp]
        raw({0xA8, pair(to, pointer)});
    }
    constexpr void load_inc(uint8_t to, uint8_t pointer) {  // MOV Rt, [Rp+]
        raw({0x98, pair(to, pointer)});
    }
    constexpr void store_at(uint8_t pointer, uint8_t from) {  // MOV [Rp], Rf
        raw({0xB8, pair(from, pointer)});
    }
    constexpr void add(uint8_t to, uint8_t from) {
        raw({0x00, pair(to, from)});
    }
    constexpr void or_(uint8_t to, uint8_t from) {
        raw({0x70, pair(to, from)});
    }
    constexpr void and_imm(uint8_t r, uint16_t v) {
        raw({0x66, uint8_t(0xF0 | r), low(v), high(v)});
    }
    constexpr void cmp_imm(uint8_t r, uint16_t v) {
        raw({0x46, uint8_t(0xF0 | r), low(v), high(v)});
    }
    constexpr void decrement(uint8_t r) {  // SUB Rr, #1
        raw({0x28, pair(r, 1)});
    }
    constexpr void shift_left(uint8_t r, uint8_t n) {
        raw({0x5C, pair(n, r)});
    }
    constexpr void shift_right(uint8_t r, uint8_t n) {
        raw({0x7C, pair(n, r)});
    }
    constexpr void ext_segment(uint8_t r) {  // EXTS Rr, #1
        raw({0xDC, r});
    }
    constexpr void ret() {
        raw({0xCB, 0x00});
    }
    constexpr void jump(Condition c, Label to) {  // JMPR
        raw({uint8_t(uint8_t(c) << 4 | 0xD), 0});
        relative(at_ - 1, to);
    }
    constexpr void call(Label to) {  // CALLR
        raw({0xBB, 0});
        relative(at_ - 1, to);
    }
    constexpr void jump_if_clear(uint8_t r, uint8_t bit, Label to) {  // JNB Rr.bit
        raw({0x9A, uint8_t(0xF0 | r), 0, uint8_t(bit << 4)});
        relative(at_ - 2, to);
    }

    // The jumps resolved and the rest filled with NOPs.
    constexpr std::array<uint8_t, Size> finish() {
        for (size_t k = 0; k < fix_count_; k++) {
            const Fix& fix = fixes_.at(k);
            // Counted in words from the next instruction.
            const auto next = static_cast<int>((fix.at + 2) & ~size_t{1});
            const int words = (static_cast<int>(labels_.at(size_t(fix.to))) - next) / 2;
            if (words < -128 || words > 127) {
                throw std::out_of_range("a jump is too far");
            }
            code_.at(fix.at) = static_cast<uint8_t>(words);
        }
        while (at_ < Size) {
            raw({0xCC, 0x00});
        }
        return code_;
    }

   private:
    struct Fix {
        size_t at = 0;
        Label to = Label::Main;
    };
    static constexpr uint8_t low(uint16_t v) {
        return uint8_t(v & 0xFF);
    }
    static constexpr uint8_t high(uint16_t v) {
        return uint8_t(v >> 8);
    }
    static constexpr uint8_t pair(uint8_t a, uint8_t b) {
        return uint8_t(a << 4 | b);
    }
    constexpr void relative(size_t at, Label to) {
        fixes_.at(fix_count_++) = {at, to};
    }

    std::array<uint8_t, Size> code_{};
    size_t at_ = 0;
    std::array<size_t, size_t(Label::Count)> labels_{};
    std::array<Fix, 32> fixes_{};
    size_t fix_count_ = 0;
};

// Infineon's secondary loader (User's Manual, fig. 11-7): fills E0'0020 to E0'00FF from the line and jumps there.
consteval std::array<uint8_t, kStage1Size> stage1() {
    using enum Label;
    Assembler<kStage1Size> a;
    a.raw({0xA5, 0x5A, 0xA5, 0xA5});  // DISWDT
    a.label(Main);
    a.store_at(1, 3);  // clear RIF
    a.label(Wait);
    a.load(4, 0);
    a.jump_if_clear(4, 14, Wait);
    a.raw({0xC9, 0xA2});  // MOVB [R10], [R2]
    constexpr auto kLast = uint16_t(kStage2Base + kStage2Size - 1);
    a.raw({0x86, 0xFA, uint8_t(kLast & 0xFF), uint8_t(kLast >> 8)});  // CMPI1 R10, #last
    a.jump(Condition::NotZero, Main);
    a.raw({0xFA, 0xE0, uint8_t(kStage2Base & 0xFF), uint8_t(kStage2Base >> 8)});  // JMPS E0'0020
    return a.finish();
}

// The read server. A reply is the words asked for, then the 16-bit sum of the request's fields and those words.
consteval std::array<uint8_t, kStage2Size> stage2() {
    using enum Label;
    constexpr uint16_t kIocr12 = 0xE958;  // P10.12's mode, through DPP3 (its reset value)
    constexpr uint16_t kTcsrl = 0x403C;   // these two through DPP1
    constexpr uint16_t kTbuf = 0x4080;
    Assembler<kStage2Size> a;
    a.store_at(1, 3);      // RIF is still set from the last byte of this program
    a.mov_imm(14, 0x0020);  // P10.12 an input with a pull-up ...
    a.mov_imm(15, 0x00A0);  // ... or U0C0's output, push-pull
    a.store(kIocr12, 14);
    a.mov_imm(4, 0x0500);  // TDEN = 1, TDSSM = 1
    a.store(kTcsrl, 4);
    a.mov_imm(11, kTbuf);
    a.call(TransmitOn);
    a.mov_imm(13, kReady);
    a.call(Put);
    a.store(kIocr12, 14);

    a.label(Command);
    a.call(Get);
    a.cmp_imm(13, kReadCommand);
    a.jump(Condition::NotZero, Command);
    a.call(Get);
    a.mov(5, 13);  // R5: segment
    a.call(GetWord);
    a.mov(6, 9);  // R6: offset
    a.call(GetWord);
    a.mov(7, 9);  // R7: words left
    a.mov(8, 5);  // R8: the sum
    a.add(8, 6);
    a.add(8, 7);
    a.call(TransmitOn);
    a.label(Loop);
    a.ext_segment(5);
    a.load_inc(9, 6);
    a.add(8, 9);
    a.call(PutWord);
    a.decrement(7);
    a.jump(Condition::NotZero, Loop);
    a.mov(9, 8);
    a.call(PutWord);
    a.store(kIocr12, 14);
    a.jump(Condition::Always, Command);

    a.label(TransmitOn);  // the host's stop bit ends before the pin is driven
    a.mov_imm(4, 5000);
    a.label(Delay);
    a.decrement(4);
    a.jump(Condition::NotZero, Delay);
    a.store(kIocr12, 15);
    a.ret();

    a.label(GetWord);  // into R9
    a.call(Get);
    a.mov(9, 13);
    a.call(Get);
    a.shift_left(13, 8);
    a.or_(9, 13);
    a.ret();

    a.label(PutWord);  // from R9
    a.mov(13, 9);
    a.and_imm(13, 0xFF);
    a.call(Put);
    a.mov(13, 9);
    a.shift_right(13, 8);  // and on into Put
    // The pin is the receiver's too, so each byte's own echo paces the next. After --enter a real chip sometimes sends
    // a byte and never flags its echo (sent, by TSIF and TBIF, but no RIF); why is not known. Waiting for ever then
    // hung with the pin driven, which silences the host as well. So give up after 65536 polls and go on.
    a.label(Put);
    a.store_at(11, 13);
    a.mov_imm(10, 0);
    a.label(Echo);
    a.load(4, 0);
    a.jump_if_clear(4, 14, NoEcho);
    a.jump(Condition::Always, Take);
    a.label(NoEcho);
    a.decrement(10);
    a.jump(Condition::NotZero, Echo);
    a.label(Take);
    a.store_at(1, 3);
    a.load(13, 2);
    a.and_imm(13, 0xFF);
    a.ret();
    a.label(Get);
    a.load(4, 0);
    a.jump_if_clear(4, 14, Get);
    a.jump(Condition::Always, Take);
    return a.finish();
}

}  // namespace detail

inline constexpr std::array<uint8_t, kStage1Size> kStage1 = detail::stage1();
inline constexpr std::array<uint8_t, kStage2Size> kStage2 = detail::stage2();

}  // namespace blackbox_flash_dump
