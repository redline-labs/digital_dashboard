// A message buffer in the register file: the CS word (CODE; SRR, IDE, RTR, DLC; the time stamp), the ID word (a standard
// id in bits 28..18, an extended one in 28..0), eight data bytes.
#pragma once

#include "flexcan/flexcan.h"

namespace sim::peripherals {

class FlexCan::MessageBuffer {
   public:
    MessageBuffer(Registers& regs, size_t index)
        : regs_(regs), base_(flexcan::kBuffers + flexcan::kBufferBytes * uint32_t(index)) {
    }
    static size_t index_of(uint32_t offset) {
        return (offset - flexcan::kBuffers) / flexcan::kBufferBytes;
    }

    uint32_t offset() const {
        return base_;
    }
    uint32_t raw_code() const {
        return regs_.get(base_, 1) & 0x0F;
    }
    flexcan::Code code() const {
        return flexcan::Code(raw_code());
    }
    void set_code(flexcan::Code code) {
        regs_.set(base_, 1, (regs_.get(base_, 1) & 0xF0) | uint32_t(code));
    }
    void set_stamp(uint32_t stamp) {
        regs_.set(base_ + 2, 2, stamp);
    }

    // empty, full or overrun
    bool receiving() const {
        const flexcan::Code c = code();
        return c == flexcan::Code::RxEmpty || c == flexcan::Code::RxFull || c == flexcan::Code::RxOverrun;
    }
    bool transmit_requested() const {
        return code() == flexcan::Code::TxOnce || code() == flexcan::Code::TxAnswerPending;
    }

    Frame frame() const {
        Frame f;
        const uint32_t format = regs_.get(base_ + 1, 1);
        const uint32_t id = regs_.get32(base_ + 4);
        f.dlc = uint8_t(format & Frame::kMaxDlc);
        f.extended = (format & kIde) != 0;
        f.remote = (format & kRtr) != 0;
        f.id = f.extended ? id & kExtendedId : (id & kStandardId) >> flexcan::kIdExtensionBits;
        for (uint32_t i = 0; i < f.data.size(); ++i) {
            f.data[i] = uint8_t(regs_.get(base_ + 8 + i, 1));
        }
        return f;
    }

    // The format has to agree; the ids are compared under `mask`.
    bool accepts(const Frame& f, uint32_t mask) const {
        if (f.extended != ((regs_.get(base_ + 1, 1) & kIde) != 0)) {
            return false;
        }
        return ((id_word(f) ^ regs_.get32(base_ + 4)) & mask & id_field(f)) == 0;
    }

    // A received frame; the CODE is the caller's. A standard id leaves the ID word's low bits.
    void store(const Frame& f) {
        const uint32_t kept = regs_.get(base_ + 1, 1) & ~uint32_t{kRtr | Frame::kMaxDlc} & 0xFF;
        regs_.set(base_ + 1, 1, kept | (f.extended ? kSrr : 0) | f.dlc);
        regs_.set32(base_ + 4, (regs_.get32(base_ + 4) & ~id_field(f)) | id_word(f));
        for (uint32_t i = 0; i < f.data.size(); ++i) {
            regs_.set(base_ + 8 + i, 1, f.data[i]);
        }
    }

   private:
    static constexpr uint32_t kSrr = 0x40, kIde = 0x20, kRtr = 0x10;  // in the CS word's second byte
    static constexpr uint32_t kExtendedId = 0x1FFFFFFF, kStandardId = 0x1FFC0000;

    static uint32_t id_field(const Frame& f) {
        return f.extended ? kExtendedId : kStandardId;
    }
    static uint32_t id_word(const Frame& f) {
        return f.extended ? f.id : f.id << flexcan::kIdExtensionBits;
    }

    Registers& regs_;
    uint32_t base_;
};

}  // namespace sim::peripherals
