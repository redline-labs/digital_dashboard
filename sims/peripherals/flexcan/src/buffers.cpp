// The message buffers: choosing and moving out what to send, matching and moving in what arrives, and the lock.
#include <algorithm>

#include "flexcan/flexcan.h"
#include "message_buffer.h"

namespace sim::peripherals {

using namespace flexcan;

namespace {

// Measured, a request on an idle bus: the module scans the buffers in use at 1.75 system clocks each and moves the
// winner out, and its frame starts 1.5 bit times after the request.
constexpr uint64_t kScanQuarterClocksPerBuffer = 7;
constexpr uint64_t kIdleStartHalfBits = 3;

// Measured: a lock released this far into the CRC field of a matching frame, or later, holds the waiting frame's move-in
// to that frame's end.
constexpr uint64_t kHeldMoveInAfterCrcBits = 1;

}  // namespace

// MAXMB, or the last there is. (The manual says a larger MAXMB stops the module; measured, it works as the last.)
size_t FlexCan::last_buffer_in_use() const {
    return std::min<size_t>(regs_.get(kMaxmb, 2) & 0x3F, variant_.buffers - 1);
}

uint32_t FlexCan::receive_mask(size_t mb) const {
    if (mcr().individual_masks()) {
        return regs_.get32(kIndividualMasks + 4 * uint32_t(mb));
    }
    return regs_.get32(mb == 14 ? kRx14Mask : mb == 15 ? kRx15Mask : kRxGlobalMask);
}

// ---- transmit

// The buffer to send next, of those armed before `armed_before`: the lowest one with LBUF, else the lowest arbitration
// field.
std::optional<size_t> FlexCan::pick_tx(uint64_t armed_before) {
    const bool lowest_buffer_first = control().has(Control::kLowestBufferFirst);
    const bool in_flight = state_.attempt == Attempt::Own && !state_.attempt_mb_deactivated;
    std::optional<size_t> best;
    uint64_t best_key = 0;
    for (size_t mb = 0; mb <= last_buffer_in_use(); ++mb) {
        const MessageBuffer buffer(regs_, mb);
        if (!buffer.transmit_requested() || state_.tx_armed_at[mb] >= armed_before ||
            (in_flight && mb == state_.attempt_mb)) {
            continue;
        }
        if (lowest_buffer_first) {
            return mb;
        }
        const uint64_t key = arbitration_key(buffer.frame());
        if (!best || key < best_key) {
            best = mb;
            best_key = key;
        }
    }
    return best;
}

uint64_t FlexCan::move_out_ticks() const {
    const uint64_t quarter_clocks = kScanQuarterClocksPerBuffer * (last_buffer_in_use() + 1);
    const uint64_t divisor = 4 * clocks_.system_hz;
    return (quarter_clocks * clocks_.tick_hz + divisor / 2) / divisor;
}

// A request on an idle bus, or one made too late for the frame that was on it.
void FlexCan::plan_idle_request(uint64_t t) {
    state_.next_choice_before = kNever;
    state_.next_copy_at = t + move_out_ticks();
    state_.own_start_at = std::max(t + kIdleStartHalfBits * bit_ticks_ / 2, state_.integrated_at);
}

// The winner leaves its buffer as it is now.
void FlexCan::move_out_next() {
    const std::optional<size_t> mb = pick_tx(state_.next_choice_before);
    state_.next_copy_at = kNever;
    state_.next_choice_before = kNever;
    if (mb) {
        state_.next_mb = uint8_t(*mb);
        state_.next_copied = true;
        state_.next_deactivated = false;
        state_.next_frame = MessageBuffer(regs_, *mb).frame();
    }
}

void FlexCan::drop_next_frame() {
    state_.next_copied = false;
    state_.next_deactivated = false;
    state_.next_copy_at = kNever;
    state_.next_choice_before = kNever;
    state_.own_start_at = 0;
}

// ---- receive

// A remote frame is stored nowhere: the first buffer waiting to answer its id (no mask) is requested.
void FlexCan::answer_remote_request(const Frame& frame) {
    if (mcr().not_receiving()) {
        return;
    }
    for (size_t mb = 0; mb <= last_buffer_in_use(); ++mb) {
        MessageBuffer buffer(regs_, mb);
        if (buffer.code() == Code::TxAnswer && buffer.accepts(frame, ~0u)) {
            buffer.set_code(Code::TxAnswerPending);
            state_.tx_armed_at[mb] = now();
            state_.tx_pending = true;
            return;
        }
    }
}

// Measured: of the buffers that match, the lowest free one (empty, or read since its last frame), else the highest,
// which is overwritten. The match is made at `matched_at`, the start of the frame's CRC field: a buffer armed from then
// on does not take it.
std::optional<size_t> FlexCan::matching_buffer(const Frame& frame, uint64_t matched_at) {
    if (mcr().not_receiving()) {
        return std::nullopt;
    }
    std::optional<size_t> highest;
    for (size_t mb = 0; mb <= last_buffer_in_use(); ++mb) {
        const MessageBuffer buffer(regs_, mb);
        if (!buffer.receiving() || state_.rx_armed_at[mb] >= matched_at || !buffer.accepts(frame, receive_mask(mb))) {
            continue;
        }
        if (buffer.code() == Code::RxEmpty || ((state_.read_since_frame >> mb) & 1) != 0) {
            return mb;
        }
        highest = mb;
    }
    return highest;
}

// Another node's frame. Measured: a move-in held for it (release_lock) comes first, and the frame follows a bit later.
void FlexCan::store(const Frame& frame, uint32_t stamp, uint64_t t, uint64_t sent) {
    const bool held = state_.move_in_at != kNever;
    if (held) {
        complete_move_in(t);
    }
    const std::optional<size_t> mb = matching_buffer(frame, state_.attempt_match);
    if (!mb) {
        statistics_.dropped++;
    } else if (held && *mb != state_.locked_mb) {
        wait_in_smb(frame, stamp, sent);
        state_.move_in_mb = uint8_t(*mb);
        state_.move_in_at = t + bit_ticks_;
    } else {
        deliver(*mb, frame, stamp, t, sent);
    }
}

// Our own frame, sent, into a matching receive buffer; a remote one is matched against the answers, as another node's.
void FlexCan::receive_own(const Frame& frame, uint32_t stamp, uint64_t t) {
    if (frame.remote) {
        answer_remote_request(frame);
        return;
    }
    if (state_.move_in_at != kNever) {
        complete_move_in(t);
    }
    if (const std::optional<size_t> mb = matching_buffer(frame, state_.attempt_match)) {
        deliver(*mb, frame, stamp, t, t);
    }
}

void FlexCan::deliver(size_t mb, const Frame& frame, uint32_t stamp, uint64_t t, uint64_t sent) {
    if (mb == state_.locked_mb) {
        statistics_.dropped += state_.smb_valid ? 1 : 0;  // (the one waiting there is lost)
        wait_in_smb(frame, stamp, sent);
    } else {
        move_in(mb, frame, stamp, t, sent);
    }
}

void FlexCan::wait_in_smb(const Frame& frame, uint32_t stamp, uint64_t sent) {
    state_.smb_frame = frame;
    state_.smb_stamp = stamp;
    state_.smb_sent = sent;
    state_.smb_valid = true;
}

void FlexCan::move_in(size_t mb, const Frame& frame, uint32_t stamp, uint64_t t, uint64_t sent) {
    MessageBuffer buffer(regs_, mb);
    const uint64_t bit = uint64_t{1} << mb;
    const bool overrun =
        (buffer.code() == Code::RxFull || buffer.code() == Code::RxOverrun) && (state_.read_since_frame & bit) == 0;
    buffer.store(frame);
    buffer.set_code(overrun ? Code::RxOverrun : Code::RxFull);
    buffer.set_stamp(stamp);
    state_.read_since_frame &= ~bit;
    state_.sent[mb] = sent;
    if (mb == 0 && control().has(Control::kTimerSync)) {
        set_timer(t, 0);
    }
    apply_stuck_buffer_bits(t);
    statistics_.overrun += overrun ? 1 : 0;
    statistics_.received++;
    state_.flags |= bit;
    update_irq();
}

// ---- the lock: one buffer at a time

void FlexCan::lock_on_cs_read(size_t mb) {
    const uint64_t bit = uint64_t{1} << mb;
    const MessageBuffer buffer(regs_, mb);
    if (on_taken && (state_.read_since_frame & bit) == 0 &&
        (buffer.code() == Code::RxFull || buffer.code() == Code::RxOverrun)) {
        on_taken({now(), state_.sent[mb], mb, buffer.frame()});
    }
    state_.read_since_frame |= bit;
    if (mb != state_.locked_mb) {
        release_lock();
        state_.locked_mb = uint8_t(mb);
    }
    // Read again before a released frame has moved in: locked again, the frame waits on (not measured).
    if (state_.move_in_at != kNever && mb == state_.move_in_mb) {
        state_.move_in_at = kNever;
        replan();
    }
}

// The waiting frame moves into the buffer it matched, at once. Measured: unless another node's frame that matches the
// buffer too is past the start of its CRC field; then where that frame would have.
void FlexCan::release_lock() {
    const uint8_t mb = state_.locked_mb;
    state_.locked_mb = kNoBuffer;
    if (mb == kNoBuffer || !state_.smb_valid || state_.move_in_at != kNever) {
        return;
    }
    const uint64_t t = now();
    state_.move_in_mb = mb;
    const bool held = state_.attempt == Attempt::Peer && completion_due() && !state_.attempt_unseen &&
                      t >= state_.attempt_match + kHeldMoveInAfterCrcBits * bit_ticks_ && t < state_.attempt_valid &&
                      MessageBuffer(regs_, mb).accepts(peer_frame_.frame, receive_mask(mb));
    if (held) {
        state_.move_in_at = state_.attempt_valid;
        replan();
    } else {
        complete_move_in(t);
    }
}

void FlexCan::complete_move_in(uint64_t t) {
    state_.move_in_at = kNever;
    state_.smb_valid = false;
    move_in(state_.move_in_mb, state_.smb_frame, state_.smb_stamp, t, state_.smb_sent);
}

// The CPU wrote the CS word of the locked buffer, or of one a released frame is about to move into: that frame is lost.
void FlexCan::deactivate_locked(size_t mb) {
    if (mb == state_.locked_mb || (state_.move_in_at != kNever && mb == state_.move_in_mb)) {
        statistics_.dropped += state_.smb_valid ? 1 : 0;
        clear_lock();
    }
}

void FlexCan::clear_lock() {
    state_.locked_mb = kNoBuffer;
    state_.smb_valid = false;
    state_.move_in_at = kNever;
}

}  // namespace sim::peripherals
