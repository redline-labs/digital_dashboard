#include "xc2300d/usic.h"

#include <algorithm>

#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::xc2300d {

namespace {
constexpr uint32_t kFdrl = 0x04, kKscfg = 0x0C, kCcr = 0x10, kInprl = 0x14, kInprh = 0x16, kBrgl = 0x1C, kBrgh = 0x1E,
                   kDx0cr = 0x20, kDx2cr = 0x28, kSctrl = 0x30, kSctrh = 0x32, kFmrl = 0x38, kFmrh = 0x3A, kTcsrl = 0x3C,
                   kTcsrh = 0x3E, kPcrl = 0x40, kPcrh = 0x42, kPsr = 0x44, kPscr = 0x48, kRbufd = 0x4C, kRbuf0 = 0x50,
                   kRbufsr = 0x58, kRbuf = 0x5C, kRbuf01srl = 0x60, kTbuf = 0x80, kTbufEnd = 0xFE, kFifo = 0x100,
                   kFifoEnd = 0x126;
constexpr unsigned kRsif = 10, kDlif = 11, kTsif = 12, kTbif = 13, kRif = 14, kAif = 15;  // PSR flags; their CCR enables too
constexpr unsigned kTsinp = 0, kTbinp = 4, kRinp = 8, kAinp = 12;                       // fields of INPRL
constexpr uint16_t kTdv = 0x0080, kSof = 0x0020, kEof = 0x0040;

model_gap::Once<4> gap;
}  // namespace

UsicChannel::UsicChannel(std::string name, uint32_t base, unsigned first_node)
    : Device(std::move(name), common::Timing::Timed), base_(base), first_node_(first_node) {
}

void UsicChannel::attach(c166::Machine& machine) {
    using c166::Access;
    Device::attach(machine);
    const auto claim = [&](uint32_t first, uint32_t last, Access on_read, Access on_write) {
        machine.claim(base_ + first, base_ + last, *this, on_read, on_write);
    };
    const auto storage = [&](uint32_t first, uint32_t last) { machine.claim_storage(base_ + first, base_ + last); };
    storage(kFdrl, kFdrl + 2);
    storage(0x08, 0x0A);  // the module's ID
    storage(kKscfg, kKscfg);
    claim(kCcr, kCcr, Access::Plain, Access::Device);
    storage(kInprl, kInprh);
    storage(0x18, 0x18);  // CCFG
    storage(kBrgl, kBrgh);
    storage(kDx0cr, kDx0cr);
    storage(kDx0cr + 4, kDx0cr + 4);
    storage(kDx2cr, kDx2cr);
    storage(kSctrl, kSctrh);
    claim(kFmrl, kFmrh, Access::Plain, Access::Device);
    claim(kTcsrl, kTcsrh, Access::Plain, Access::Device);
    storage(kPcrl, kPcrh);
    claim(kPsr, kPsr, Access::Plain, Access::Device);
    claim(kPscr, kPscr, Access::Plain, Access::Device);
    claim(kRbufd, kRbufd, Access::Plain, Access::Device);
    claim(kRbuf0, kRbuf0, Access::Plain, Access::Device);
    claim(kRbuf0 + 4, kRbuf0 + 4, Access::Plain, Access::Device);
    claim(kRbufsr, kRbufsr, Access::Plain, Access::Device);
    claim(kRbuf, kRbuf, Access::Device, Access::Device);
    claim(kRbuf01srl, kRbuf01srl + 2, Access::Plain, Access::Device);
    claim(kTbuf, kTbufEnd, Access::Plain, Access::Device);
    claim(kFifo, kFifoEnd, Access::Plain, Access::Device);
}

void UsicChannel::reset() {
    shifted_ = kNever;
    frame_bits_ = 0;
    received_ = {};
    received_count_ = 0;
    line_.clear();
    arrives_ = kNever;
    line_free_ = 0;
    set_reg(base_ + 0x08, 0xC000);
    set_reg(base_ + 0x0A, 0x003A);
    set_reg(base_ + 0x18, 0x00CF);
}

UsicChannel::Protocol UsicChannel::protocol() const {
    switch (at(kCcr) & 0xF) {
        case 1: return Protocol::Ssc;
        case 2: return Protocol::Asc;
        default: return Protocol::None;
    }
}

double UsicChannel::bit_rate() const {
    const Protocol p = protocol();
    if (p == Protocol::None) {
        return 0;
    }
    const uint16_t divider = at(kFdrl);
    const unsigned step = divider & 0x3FF;
    double rate = double(m().cfg.clock_hz);
    switch (divider >> 14) {
        case 1: rate /= 1024.0 - step; break;
        case 2: rate *= step / 1024.0; break;
        default: return 0;  // the fractional divider is off
    }
    const uint16_t low = at(kBrgl);
    rate /= (low & 0x10) != 0 ? 2 : 1;
    rate /= (at(kBrgh) & 0x3FF) + 1;
    return p == Protocol::Ssc ? rate / 2 : rate / ((low >> 8 & 3) + 1) / ((low >> 10 & 0x1F) + 1);
}

uint64_t UsicChannel::word_cycles() const {
    const unsigned bits = (at(kSctrh) >> 8 & 0xFu) + 1;
    const unsigned framing = protocol() == Protocol::Asc ? ((at(kPcrl) & 2) != 0 ? 3 : 2) : 0;
    const double rate = bit_rate();
    return rate <= 0 ? 0 : uint64_t(double(m().cfg.clock_hz) * (bits + framing) / rate + 0.5);
}

void UsicChannel::flag(unsigned bit, unsigned enable, unsigned pointer) {
    set_reg(base_ + kPsr, uint16_t(at(kPsr) | (1u << bit)));
    if ((at(kCcr) >> enable & 1) != 0) {
        const unsigned line = at(kInprl) >> pointer & 3u;
        if (line < 3) {
            m().request(first_node_ + line);
        }
    }
}

void UsicChannel::start(uint64_t now) {
    const uint16_t control = at(kTcsrl);
    if (shifted_ != kNever || (control & kTdv) == 0 || protocol() == Protocol::None) {
        return;
    }
    if ((control >> 10 & 3) != 1) {
        if ((control >> 10 & 3) != 0) {
            model_gap::warn(gap, 0, "xc2300d: {}: transmission gated by an input", name());
        }
        return;
    }
    const uint64_t cycles = word_cycles();
    if (cycles == 0) {
        return;
    }
    shifting_ = at(kTbuf);
    shifted_ = now + cycles;
    if (protocol() == Protocol::Ssc) {
        if ((control & kSof) != 0) {
            frame_bits_ = 0;
        }
    }
    const uint16_t single_shot = control & 0x0100;
    set_reg(base_ + kTcsrl, uint16_t(control & ~((single_shot != 0 ? kTdv : 0) | kSof)));
    flag(kTbif, kTbif, kTbinp);
    if (protocol() == Protocol::Ssc) {
        flag(kRsif, kRsif, kTbinp);
    }
}

void UsicChannel::show_buffer() {
    set_reg(base_ + kRbuf, received_[0]);
    set_reg(base_ + kRbufd, received_[0]);
    set_reg(base_ + kRbuf0, received_[0]);
    set_reg(base_ + kRbufsr, uint16_t((at(kSctrh) >> 8 & 0xF) | (received_count_ > 0 ? 0x2000 : 0) |
                                     (received_count_ > 1 ? 0x4000 : 0)));
}

void UsicChannel::receive(uint16_t word, bool first_of_frame) {
    if (received_count_ == received_.size()) {
        received_[1] = word;
        flag(kDlif, kDlif, kTbinp);
    } else {
        received_[received_count_++] = word;
    }
    show_buffer();
    if (first_of_frame) {
        flag(kAif, kAif, kAinp);
    } else {
        flag(kRif, kRif, kRinp);
    }
}

void UsicChannel::sync(uint64_t now) {
    while (next_event() <= now) {
        if (shifted_ <= arrives_) {
            const uint64_t t = shifted_;
            shifted_ = kNever;
            const unsigned bits = (at(kSctrh) >> 8 & 0xFu) + 1;
            const auto word = uint16_t(shifting_ & ((1u << bits) - 1));
            flag(kTsif, kTsif, kTsinp);
            if (protocol() == Protocol::Ssc) {
                const bool first = frame_bits_ == 0;
                frame_bits_ += bits;
                const unsigned frame = (at(kSctrh) & 0x3Fu) + 1;
                if ((frame < 64 && frame_bits_ >= frame) || (at(kTcsrl) & kEof) != 0) {
                    frame_bits_ = 0;
                    set_reg(base_ + kTcsrl, uint16_t(at(kTcsrl) & ~kEof));
                }
                unsigned in = (1u << bits) - 1;
                if (target != nullptr) {
                    if (bits != 8 && bits != 16) {
                        model_gap::warn(gap, 1, "xc2300d: {}: an SSC word of {} bits", name(), bits);
                    }
                    in = bits > 8 ? unsigned(target->exchange(uint8_t(word >> 8))) << 8 : 0u;
                    in |= target->exchange(uint8_t(word));
                }
                receive(uint16_t(in), first);
            }
            if (on_word) {
                on_word(word, t);
            }
            start(t);
        } else {
            const uint64_t t = arrives_;
            arrives_ = kNever;
            line_free_ = t;
            const uint16_t word = line_.front();
            line_.pop_front();
            if (protocol() == Protocol::Asc) {
                receive(word, false);
            }
            if (!line_.empty()) {
                arrives_ = t + std::max<uint64_t>(word_cycles(), 1);
            }
        }
    }
}

void UsicChannel::feed(uint16_t word) {
    line_.push_back(word);
    if (arrives_ == kNever) {
        const uint64_t now = m().now();
        arrives_ = std::max(now, line_free_) + std::max<uint64_t>(word_cycles(), 1);
        m().reschedule(arrives_);
    }
}

uint16_t UsicChannel::read(uint32_t address) {
    const uint16_t value = reg(address);
    if (address == base_ + kRbuf && received_count_ != 0) {
        received_count_--;
        if (received_count_ != 0) {
            received_[0] = received_[1];
        }
        show_buffer();
    }
    return value;
}

uint16_t UsicChannel::peek(uint32_t address) {
    return reg(address);
}

void UsicChannel::write(uint32_t address, uint16_t value, uint16_t mask) {
    const uint32_t offset = address - base_;
    const uint64_t now = m().now();
    if (offset >= kTbuf && offset <= kTbufEnd) {
        set_reg(base_ + kTbuf, merged(base_ + kTbuf, value, mask));
        set_reg(base_ + kTcsrl, uint16_t(at(kTcsrl) | kTdv));
        if (protocol() == Protocol::None && (at(kCcr) & 0xF) != 0) {
            model_gap::warn(gap, 2, "xc2300d: {}: protocol {} is not modelled", name(), at(kCcr) & 0xF);
        }
        start(now);
        return;
    }
    switch (offset) {
        case kCcr:
            set_reg(address, merged(address, value, mask));
            if (protocol() == Protocol::None) {
                shifted_ = kNever;
                frame_bits_ = 0;
                received_count_ = 0;
                show_buffer();
            } else if (protocol() == Protocol::Asc && (at(kPcrl) & 4) == 0) {
                set_reg(base_ + kPsr, uint16_t(at(kPsr) | 0x0003));  // TXIDLE, RXIDLE
            }
            start(now);
            return;
        case kTcsrl:
            value = merged(address, value, mask);
            set_reg(address, uint16_t((value & ~kTdv) | (at(kTcsrl) & kTdv)));
            start(now);
            return;
        case kPsr:
            set_reg(address, uint16_t(reg(address) | value));
            return;
        case kPscr:
            set_reg(base_ + kPsr, uint16_t(at(kPsr) & ~value));
            return;
        case kFmrl:
            if ((value & 3) == 2) {  // MTDV: clear
                set_reg(base_ + kTcsrl, uint16_t(at(kTcsrl) & ~kTdv));
            } else if ((value & 3) == 1) {
                set_reg(base_ + kTcsrl, uint16_t(at(kTcsrl) | kTdv));
                start(now);
            }
            return;
        default:
            if (offset >= kFifo && value != 0) {
                model_gap::warn(gap, 3, "xc2300d: {}: the FIFO is not modelled (+{:03X} = {:04X})", name(), offset, value);
            }
            return;
    }
}

void UsicChannel::save(std::vector<uint8_t>& out) const {
    common::put_value(out, shifted_);
    common::put_value(out, shifting_);
    common::put_value(out, frame_bits_);
    common::put_value(out, received_);
    common::put_value(out, received_count_);
    common::put_value(out, arrives_);
    common::put_value(out, line_free_);
    common::put_value(out, uint32_t(line_.size()));
    for (const uint16_t word : line_) {
        common::put_value(out, word);
    }
}

void UsicChannel::load(const uint8_t*& in) {
    common::get_value(in, shifted_);
    common::get_value(in, shifting_);
    common::get_value(in, frame_bits_);
    common::get_value(in, received_);
    common::get_value(in, received_count_);
    common::get_value(in, arrives_);
    common::get_value(in, line_free_);
    uint32_t count = 0;
    common::get_value(in, count);
    line_.clear();
    for (uint32_t k = 0; k < count; k++) {
        uint16_t word = 0;
        common::get_value(in, word);
        line_.push_back(word);
    }
}

}  // namespace sim::xc2300d
