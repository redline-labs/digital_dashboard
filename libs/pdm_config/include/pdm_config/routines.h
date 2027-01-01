// SPDX-License-Identifier: GPL-3.0-or-later
//
// The HC08 routine of each logic operation, as the firmware calls it (see the
// end of layout.h). They are PDM Manager's own routines, instruction for
// instruction, built here from the fragments they share: an image we compile is
// the image PDM Manager would have, which is what makes 60 of its images a test
// of the whole compiler. So "improving" one is a change of format, not a cleanup.
#ifndef PDM_CONFIG_ROUTINES_H
#define PDM_CONFIG_ROUTINES_H

#include <cstdint>
#include <span>
#include <vector>

#include "pdm_config/assembler.h"
#include "pdm_config/layout.h"

namespace pdm_config::routines
{

// A channel as a routine reads it: the live value, or the failsafe one while the
// CAN message that carries it is overdue.
struct Source
{
    uint16_t channel = 0;
    uint8_t mask = 0;
    uint8_t failsafe = 0;
    int timeout_bit = 7; // of layout::kZpTimeouts; 7 never times out
};

// How long a change has to last before it counts, x 20 ms.
struct Times
{
    uint16_t on = 0;
    uint16_t off = 0;
};

enum class Compare
{
    AtLeast,
    Below,
    Equal,
    NotEqual,
};

enum class Combine
{
    And,
    Or,
    Xor,
};

namespace detail
{

namespace zp = layout;
using Label = Assembler::Label;

inline constexpr uint8_t kLeft = zp::kZpOperands;
inline constexpr uint8_t kRight = zp::kZpOperands + 1;
// What a routine returns when it has written its own channel.
inline constexpr uint8_t kNoResult = 0x80;

// The limit that applies to leaving the state the operation is in.
constexpr void set_limit(Assembler& a, uint16_t from_off, uint16_t from_on)
{
    Label off;
    Label store;
    a.bit(1);
    a.beq(off);
    a.ldhx(from_on);
    a.bra(store);
    a.bind(off);
    a.ldhx(from_off);
    a.bind(store);
    a.sthx_zp(zp::kZpLimit);
}

constexpr void no_limit(Assembler& a)
{
    a.clr_zp(zp::kZpLimit);
    a.clr_zp(zp::kZpLimit + 1);
}

enum class Bits
{
    Masked,
    All,
};

constexpr void read(Assembler& a, const Source& source, uint8_t to, Bits bits = Bits::Masked)
{
    Label live;
    Label done;
    a.brclr(source.timeout_bit, zp::kZpTimeouts, live);
    a.lda(source.failsafe);
    a.bra(done);
    a.bind(live);
    a.ldhx_zp(zp::kZpChannels);
    a.lda_x16(source.channel);
    if (bits == Bits::Masked)
    {
        a.and_(source.mask);
    }
    a.bind(done);
    a.sta_zp(to);
}

constexpr void return_value(Assembler& a, bool value)
{
    if (value)
    {
        a.lda(1);
    }
    else
    {
        a.clra();
    }
    a.rts();
}

// The same for a routine that keeps the state it was called with on the stack.
constexpr void pop_return(Assembler& a, bool value)
{
    if (value)
    {
        a.lda(1);
    }
    else
    {
        a.clra();
    }
    a.pulh();
    a.rts();
}

constexpr void return_state(Assembler& a)
{
    a.tsx();
    a.lda_x();
    a.pulh();
    a.rts();
}

constexpr void invert_state(Assembler& a)
{
    Label on;
    Label store;
    a.tsx();
    a.tst_x();
    a.bne(on);
    a.lda(1);
    a.bra(store);
    a.bind(on);
    a.clra();
    a.bind(store);
    a.sta_x();
}

constexpr void remember(Assembler& a, uint8_t index)
{
    a.lda(1);
    a.sta_x(index);
}

// X:A / k, or 255 if that does not fit. The high byte is in H.
constexpr void divide_and_store(Assembler& a, uint8_t k, uint16_t own, Label* done = nullptr)
{
    Label fits;
    a.ldx(k);
    a.div();
    a.bcc(fits);
    a.lda(0xFF);
    a.bind(fits);
    if (done != nullptr)
    {
        a.bind(*done);
    }
    a.ldhx_zp(zp::kZpChannels);
    a.sta_x16(own);
    a.lda(kNoResult);
    a.rts();
}

} // namespace detail

// After the last operation, for every channel past it.
constexpr std::vector<uint8_t> unused()
{
    Assembler a;
    detail::return_value(a, false);
    return a.take();
}

constexpr std::vector<uint8_t> compare(Compare how, const Source& left, uint8_t k, Times times)
{
    Assembler a;
    detail::Label no;
    detail::set_limit(a, times.on, times.off);
    detail::read(a, left, detail::kLeft);
    switch (how)
    {
    case Compare::AtLeast:
        a.cmp(k);
        a.bcs(no);
        break;
    case Compare::Below:
        a.cmp(k);
        a.bcc(no);
        break;
    case Compare::Equal:
        a.cmp(k);
        a.bne(no);
        break;
    case Compare::NotEqual:
        a.cbeqa(k, no);
        break;
    }
    detail::return_value(a, true);
    a.bind(no);
    detail::return_value(a, false);
    return a.take();
}

constexpr std::vector<uint8_t> bit_and(const Source& left, uint8_t k, Times times)
{
    Assembler a;
    detail::Label no;
    detail::set_limit(a, times.on, times.off);
    detail::read(a, left, detail::kLeft, detail::Bits::All);
    a.bit(k);
    a.beq(no);
    detail::return_value(a, true);
    a.bind(no);
    detail::return_value(a, false);
    return a.take();
}

constexpr std::vector<uint8_t> combine(Combine how, const Source& left, const Source& right, Times times)
{
    Assembler a;
    detail::Label yes;
    detail::Label no;
    detail::set_limit(a, times.on, times.off);
    detail::read(a, left, detail::kLeft);
    detail::read(a, right, detail::kRight);
    a.tst_zp(detail::kLeft);
    switch (how)
    {
    case Combine::And:
        a.beq(no);
        a.tst_zp(detail::kRight);
        a.beq(no);
        break;
    case Combine::Or:
        a.bne(yes);
        a.tst_zp(detail::kRight);
        a.beq(no);
        break;
    case Combine::Xor:
    {
        detail::Label left_off;
        a.beq(left_off);
        a.tst_zp(detail::kRight);
        a.bne(no);
        detail::return_value(a, true);
        a.bind(left_off);
        a.tst_zp(detail::kRight);
        a.beq(no);
        break;
    }
    }
    a.bind(yes);
    detail::return_value(a, true);
    a.bind(no);
    detail::return_value(a, false);
    return a.take();
}

struct Overrides
{
    Source on;  // forces the result on
    Source off; // forces it off
};

constexpr std::vector<uint8_t> toggle(uint8_t index, bool falling, const Source& left, const Overrides* overrides)
{
    Assembler a;
    a.psha();
    detail::no_limit(a);
    if (overrides != nullptr)
    {
        detail::Label not_on;
        detail::read(a, overrides->on, detail::kLeft);
        a.beq(not_on);
        a.ldhx_zp(layout::kZpMemory);
        detail::remember(a, index);
        a.pulh();
        a.rts();
        a.bind(not_on);
        detail::Label not_off;
        detail::read(a, overrides->off, detail::kLeft);
        a.beq(not_off);
        a.ldhx_zp(layout::kZpMemory);
        a.clr_x(index);
        detail::pop_return(a, false);
        a.bind(not_off);
    }
    // The memory byte is the input as it was: an edge is a difference from it.
    detail::Label low;
    detail::Label same;
    detail::Label end;
    detail::read(a, left, detail::kLeft);
    a.beq(low);
    a.ldhx_zp(layout::kZpMemory);
    if (falling)
    {
        detail::remember(a, index);
        a.bra(end);
        a.bind(low);
        a.ldhx_zp(layout::kZpMemory);
        a.tst_x(index);
        a.beq(same);
        detail::invert_state(a);
        a.ldhx_zp(layout::kZpMemory);
        a.bind(same);
        a.clr_x(index);
    }
    else
    {
        a.tst_x(index);
        a.bne(same);
        detail::invert_state(a);
        a.ldhx_zp(layout::kZpMemory);
        a.bind(same);
        detail::remember(a, index);
        a.bra(end);
        a.bind(low);
        a.ldhx_zp(layout::kZpMemory);
        a.clr_x(index);
    }
    a.bind(end);
    detail::return_state(a);
    return a.take();
}

constexpr std::vector<uint8_t> set_reset(const Source& set, const Source& reset, Times times)
{
    Assembler a;
    detail::Label not_set;
    detail::Label not_reset;
    a.psha();
    detail::set_limit(a, times.on, times.off);
    detail::read(a, set, detail::kLeft);
    detail::read(a, reset, detail::kRight);
    a.tst_zp(detail::kLeft);
    a.beq(not_set);
    detail::pop_return(a, true);
    a.bind(not_set);
    a.tst_zp(detail::kRight);
    a.beq(not_reset);
    detail::pop_return(a, false);
    a.bind(not_reset);
    detail::return_state(a);
    return a.take();
}

constexpr std::vector<uint8_t> flash(uint8_t index, const Source& left, Times times)
{
    Assembler a;
    detail::Label off;
    detail::Label running;
    detail::Label dark;
    a.psha();
    detail::read(a, left, detail::kLeft);
    a.beq(off);
    a.ldhx_zp(layout::kZpMemory);
    a.tst_x(index);
    a.bne(running);
    detail::no_limit(a);
    detail::remember(a, index);
    a.pulh();
    a.rts();
    a.bind(running);
    detail::remember(a, index);
    a.tsx();
    a.lda_x();
    a.bit(1);
    a.beq(dark);
    a.ldhx(times.on);
    a.sthx_zp(layout::kZpLimit);
    detail::pop_return(a, false);
    a.bind(dark);
    a.ldhx(times.off);
    a.sthx_zp(layout::kZpLimit);
    detail::pop_return(a, true);
    a.bind(off);
    detail::no_limit(a);
    a.ldhx_zp(layout::kZpMemory);
    a.clr_x(index);
    a.pulh();
    a.rts();
    return a.take();
}

// Above `high`, `active_high`; below `low`, not that; between, as it was.
// `high_plus_1` because the comparison is "at least".
constexpr std::vector<uint8_t> hysteresis(
    bool active_high, const Source& left, uint8_t high_plus_1, uint8_t low, Times times)
{
    Assembler a;
    detail::Label not_above;
    detail::Label not_below;
    a.psha();
    detail::set_limit(a, active_high ? times.on : times.off, active_high ? times.off : times.on);
    detail::read(a, left, detail::kLeft, detail::Bits::All);
    a.cmp(high_plus_1);
    a.bcs(not_above);
    detail::pop_return(a, active_high);
    a.bind(not_above);
    a.cmp(low);
    a.bcc(not_below);
    detail::pop_return(a, !active_high);
    a.bind(not_below);
    detail::return_state(a);
    return a.take();
}

constexpr std::vector<uint8_t> pulse(uint8_t index, bool falling, const Source& left, uint16_t width)
{
    constexpr uint8_t kEdge = layout::kZpLimit; // its high byte doubles as a flag
    Assembler a;
    detail::Label low;
    detail::Label seen;
    detail::Label decide;
    a.psha();
    detail::read(a, left, detail::kLeft);
    a.clr_zp(kEdge);
    a.tst_zp(detail::kLeft);
    a.beq(low);
    a.ldhx_zp(layout::kZpMemory);
    if (falling)
    {
        detail::remember(a, index);
        a.bra(decide);
        a.bind(low);
        a.ldhx_zp(layout::kZpMemory);
        a.tst_x(index);
        a.beq(seen);
        a.bset(0, kEdge);
        a.bind(seen);
        a.clr_x(index);
    }
    else
    {
        a.tst_x(index);
        a.bne(seen);
        a.bset(0, kEdge);
        a.bind(seen);
        detail::remember(a, index);
        a.bra(decide);
        a.bind(low);
        a.ldhx_zp(layout::kZpMemory);
        a.clr_x(index);
    }
    a.bind(decide);

    detail::Label running;
    detail::Label hold;
    detail::Label done;
    a.tsx();
    a.tst_x();
    a.bne(running);
    a.brclr(0, kEdge, done);
    detail::no_limit(a);
    detail::pop_return(a, true);
    a.bind(running);
    a.brclr(0, kEdge, hold);
    // Another edge starts the pulse again.
    a.ldhx_zp(layout::kZpTimers);
    a.clra();
    a.sta_x16(static_cast<uint16_t>(2 * index));
    a.sta_x16(static_cast<uint16_t>(2 * index + 1));
    a.bind(hold);
    a.ldhx(width);
    a.sthx_zp(layout::kZpLimit);
    a.bind(done);
    detail::pop_return(a, false);
    return a.take();
}

// The 16-bit value at channels `high` and `low`, over k, to channel `own`.
constexpr std::vector<uint8_t> divide(uint16_t high, uint16_t low, uint16_t mask, uint8_t k, uint16_t own)
{
    Assembler a;
    a.ldhx_zp(layout::kZpChannels);
    if (mask != 0)
    {
        a.lda_x16(high);
        a.and_(static_cast<uint8_t>(mask >> 8));
        a.psha();
        a.lda_x16(low);
        a.and_(static_cast<uint8_t>(mask));
        a.pulh();
        detail::divide_and_store(a, k, own);
        return a.take();
    }
    // Without a mask the value is signed, and below 0 gives 0.
    detail::Label positive;
    detail::Label store;
    a.lda_x16(low);
    a.ldx_x16(high);
    a.bpl(positive);
    a.lda(0);
    a.bra(store);
    a.bind(positive);
    a.pshx();
    a.pulh();
    detail::divide_and_store(a, k, own, &store);
    return a.take();
}

struct Counter
{
    Source up;
    bool up_falling = false;
    bool up_wraps = false;
    Source down;
    bool down_falling = false;
    bool down_wraps = false;
    uint8_t lowest = 0;
    uint8_t highest = 0;
    Source override1; // while true, the count is value1
    uint8_t value1 = 0;
    Source override2;
    uint8_t value2 = 0;
};

constexpr std::vector<uint8_t> counter(uint8_t index, uint16_t own, const Counter& c)
{
    constexpr uint8_t kSeen = layout::kZpScratch;
    constexpr uint8_t kCount = layout::kZpScratch + 1;
    Assembler a;

    // 1 while the input is on the side that counts.
    const auto side = [&](const Source& source, bool falling, uint8_t to) {
        detail::Label live;
        detail::Label low;
        detail::Label done;
        a.brclr(source.timeout_bit, layout::kZpTimeouts, live);
        a.lda(source.failsafe);
        a.bra(done);
        a.bind(live);
        a.ldhx_zp(layout::kZpChannels);
        a.lda_x16(source.channel);
        a.bit(source.mask);
        a.beq(low);
        a.lda(falling ? 0 : 1);
        a.bra(done);
        a.bind(low);
        a.lda(falling ? 1 : 0);
        a.bind(done);
        a.sta_zp(to);
    };
    side(c.up, c.up_falling, detail::kLeft);
    side(c.down, c.down_falling, detail::kRight);

    a.ldhx_zp(layout::kZpChannels);
    a.lda_x16(own);
    a.sta_zp(kCount);
    a.ldhx_zp(layout::kZpMemory);
    a.lda_x(index);
    a.sta_zp(kSeen);
    detail::Label in_range;
    a.lda_zp(kCount);
    a.cmp(c.lowest);
    a.bcc(in_range);
    a.mov(c.lowest, kCount);
    a.bind(in_range);

    // Past the end it goes to `limit`.
    const auto count = [&](uint8_t input, int seen_bit, bool up, uint8_t limit) {
        detail::Label idle;
        detail::Label seen;
        detail::Label at_end;
        detail::Label done;
        a.tst_zp(input);
        a.beq(idle);
        a.brset(seen_bit, kSeen, seen);
        a.lda_zp(kCount);
        if (up)
        {
            a.cmp(c.highest);
            a.bcc(at_end);
            a.inc_zp(kCount);
        }
        else
        {
            a.cmp(static_cast<uint8_t>(c.lowest + 1));
            a.bcs(at_end);
            a.dec_zp(kCount);
        }
        a.bra(seen);
        a.bind(at_end);
        a.mov(limit, kCount);
        a.bind(seen);
        a.bset(seen_bit, kSeen);
        a.bra(done);
        a.bind(idle);
        a.bclr(seen_bit, kSeen);
        a.bind(done);
    };
    count(detail::kLeft, 0, true, c.up_wraps ? c.lowest : c.highest);
    count(detail::kRight, 1, false, c.down_wraps ? c.highest : c.lowest);

    detail::read(a, c.override1, detail::kLeft);
    detail::read(a, c.override2, detail::kRight);
    detail::Label not_first;
    detail::Label forced;
    detail::Label not_forced;
    a.tst_zp(detail::kLeft);
    a.beq(not_first);
    a.lda(c.value1);
    a.bra(forced);
    a.bind(not_first);
    a.tst_zp(detail::kRight);
    a.beq(not_forced);
    a.lda(c.value2);
    a.bind(forced);
    a.sta_zp(kCount);
    a.bind(not_forced);
    a.lda_zp(kCount);
    a.ldhx_zp(layout::kZpChannels);
    a.sta_x16(own);
    a.lda_zp(kSeen);
    a.ldhx_zp(layout::kZpMemory);
    a.sta_x(index);
    a.lda(detail::kNoResult);
    a.rts();
    return a.take();
}

struct Led
{
    Source source;
    uint8_t number = 0; // bit of the 8 scratch bytes
};

// Gathers the LED bits of one keypad in the scratch bytes.
constexpr std::vector<uint8_t> keypad(std::span<const Led> leds)
{
    Assembler a;
    for (uint8_t i = 0; i < 8; ++i)
    {
        a.clr_zp(static_cast<uint8_t>(layout::kZpScratch + i));
    }
    for (const Led& led : leds)
    {
        detail::Label on;
        detail::Label off;
        if (led.source.timeout_bit != 7)
        {
            a.brset(led.source.timeout_bit, layout::kZpTimeouts, led.source.failsafe != 0 ? on : off);
        }
        a.ldhx_zp(layout::kZpChannels);
        a.lda_x16(led.source.channel);
        a.bit(led.source.mask);
        a.beq(off);
        a.bind(on);
        a.bset(led.number & 7, static_cast<uint8_t>(layout::kZpScratch + (led.number >> 3)));
        a.bind(off);
    }
    a.rts();
    return a.take();
}

} // namespace pdm_config::routines

#endif // PDM_CONFIG_ROUTINES_H
