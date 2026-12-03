#include "zynq7000/can.h"

#include <algorithm>

#include "common/model_gap.h"
#include "common/registers.h"
#include "common/snapshot_io.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

sim::model_gap::Once<1> timing_while_running;

}  // namespace

namespace can {

Words to_words(const common::CanFrame& frame) {
    Words w;
    if (frame.isExtended) {
        const uint32_t id = frame.id & 0x1FFFFFFF;
        w.id = ((id >> 18) & 0x7FF) << 21 | 1u << 20 | 1u << 19 | (id & 0x3FFFF) << 1 | (frame.isRTR ? 1u : 0u);
    } else {
        w.id = (frame.id & 0x7FF) << 21 | (frame.isRTR ? 1u << 20 : 0u);
    }
    const uint8_t len = std::min<uint8_t>(frame.len, 8);
    w.dlc = uint32_t(len) << 28;
    const auto& d = frame.data;
    w.data1 = uint32_t(d[0]) << 24 | uint32_t(d[1]) << 16 | uint32_t(d[2]) << 8 | d[3];
    w.data2 = uint32_t(d[4]) << 24 | uint32_t(d[5]) << 16 | uint32_t(d[6]) << 8 | d[7];
    return w;
}

common::CanFrame from_words(const Words& w) {
    common::CanFrame f;
    f.isExtended = (w.id & (1u << 19)) != 0;
    if (f.isExtended) {
        f.id = ((w.id >> 21) & 0x7FF) << 18 | ((w.id >> 1) & 0x3FFFF);
        f.isRTR = (w.id & 1u) != 0;
    } else {
        f.id = (w.id >> 21) & 0x7FF;
        f.isRTR = (w.id & (1u << 20)) != 0;
    }
    // a DLC of 9..15 still carries eight bytes
    f.len = static_cast<uint8_t>(std::min<uint32_t>(w.dlc >> 28, 8));
    for (unsigned k = 0; k < 4; ++k) {
        f.data[k] = static_cast<uint8_t>(w.data1 >> (24 - 8 * k));
        f.data[4 + k] = static_cast<uint8_t>(w.data2 >> (24 - 8 * k));
    }
    return f;
}

}  // namespace can

using namespace can;

CanPs::CanPs(std::string name, uint64_t ref_hz) : MmioDevice(std::move(name), common::Timing::Timed), ref_hz_(ref_hz) {
    soft_reset();
}

CanPs::Mode CanPs::mode() const {
    if ((srr_ & kCen) == 0) {
        return Mode::Config;
    }
    if (msr_ & kLback) {
        return Mode::Loopback;
    }
    if (msr_ & kSleep) {
        return Mode::Sleep;
    }
    if (msr_ & kSnoop) {
        return Mode::Snoop;
    }
    return Mode::Normal;
}

uint32_t CanPs::bit_rate() const {
    if (mode() == Mode::Config) {
        return 0;
    }
    const uint64_t quanta = 1 + ((btr_ & 0xF) + 1) + (((btr_ >> 4) & 0x7) + 1);
    return static_cast<uint32_t>(ref_hz_ / ((uint64_t(brpr_ & 0xFF) + 1) * quanta));
}

uint64_t CanPs::frame_ticks(const common::CanFrame& frame) const {
    const uint32_t rate = bit_rate();
    if (rate == 0 || !host) {
        return 1;
    }
    // the frame without stuff bits: SOF, arbitration, control, data, CRC, ACK, EOF and the intermission
    const uint64_t bits = (frame.isExtended ? 67u : 47u) + 8u * common::classic_payload_bytes(frame);
    return std::max<uint64_t>(1, bits * host->hz() / rate);
}

uint16_t CanPs::timestamp(uint64_t t) const {
    // counts bit times since TCR last cleared it
    const uint32_t rate = bit_rate();
    if (rate == 0 || !host || t < ts_anchor_) {
        return 0;
    }
    return static_cast<uint16_t>((t - ts_anchor_) * rate / host->hz());
}

uint32_t CanPs::status() const {
    uint32_t sr = 0;
    switch (mode()) {
        case Mode::Config:
            sr |= kSrConfig;
            break;
        case Mode::Normal:
            sr |= kSrNormal;
            break;
        case Mode::Loopback:
            sr |= kSrLback;
            break;
        case Mode::Snoop:
            sr |= kSrSnoop;
            break;
        case Mode::Sleep:
            sr |= kSrSleep;
            break;
    }
    if (mode() != Mode::Config) {
        sr |= kSrErrorActive | (in_flight_ ? kSrBbsy : kSrBidle);
    }
    if (hpb_full_) sr |= kSrTxbfll;
    if (tx_fifo_.size() >= kFifo) sr |= kSrTxfll;
    return sr;
}

void CanPs::update_irq() {
    const bool level = (isr_ & ier_ & kIrqMask) != 0;
    if (level != level_) {
        level_ = level;
        irq.set(level, now());
    }
}

void CanPs::raise(uint32_t bits) {
    isr_ |= bits;
}

void CanPs::update_fifo_levels() {
    if (tx_fifo_.empty()) raise(kTxfemp);
    if (tx_fifo_.size() <= ((wir_ >> 8) & 0xFF)) raise(kTxfwmemp);
    if (rx_fifo_.size() > (wir_ & 0xFF)) raise(kRxfwmfll);
}

bool CanPs::accepts(uint32_t id_word) const {
    if ((afr_ & 0xF) == 0) {
        return true;  // no filter in use: everything is taken
    }
    for (unsigned k = 0; k < 4; ++k) {
        if ((afr_ >> k) & 1) {
            if ((id_word & afmr_[k]) == (afir_[k] & afmr_[k])) {
                return true;
            }
        }
    }
    return false;
}

void CanPs::take(Words w, uint64_t t) {
    if (!accepts(w.id)) {
        return;
    }
    if (rx_fifo_.size() >= kFifo) {
        raise(kRxoflw);
        return;
    }
    w.dlc = (w.dlc & 0xF0000000u) | timestamp(t);
    rx_fifo_.push_back(w);
    ++received_;
    raise(kRxok | kRxnemp);
    update_fifo_levels();
}

bool CanPs::receive(const common::CanFrame& frame, const common::CanNode&, uint64_t t) {
    switch (mode()) {
        case Mode::Config:
        case Mode::Loopback:  // loopback is cut off from the bus
            return false;
        case Mode::Sleep:
            msr_ &= ~kSleep;  // bus activity wakes it, and the frame is received
            raise(kWkup);
            break;
        case Mode::Normal:
        case Mode::Snoop:
            break;
    }
    if (frame.isFD || frame.isError) {
        return false;
    }
    take(to_words(frame), t);
    update_irq();
    return true;
}

void CanPs::start_next(uint64_t t) {
    if (in_flight_) {
        return;
    }
    switch (mode()) {
        case Mode::Normal:
        case Mode::Loopback:
            break;
        case Mode::Config:
        case Mode::Snoop:
        case Mode::Sleep:
            return;
    }
    if (hpb_full_) {
        flight_ = hpb_;
        hpb_full_ = false;
    } else if (!tx_fifo_.empty()) {
        flight_ = tx_fifo_.front();
        tx_fifo_.pop_front();
        update_fifo_levels();
    } else {
        return;
    }
    in_flight_ = true;
    tx_done_ = t + frame_ticks(from_words(flight_));
    if (host) {
        host->reschedule(tx_done_);
    }
}

void CanPs::sync(uint64_t t) {
    while (in_flight_ && t >= tx_done_) {
        const uint64_t done = tx_done_;
        in_flight_ = false;
        tx_done_ = kNever;
        ++sent_;
        raise(kTxok);
        if (mode() == Mode::Loopback) {
            take(flight_, done);
        } else if (bus_) {
            bus_->send(*this, from_words(flight_), done);
        }
        start_next(done);
    }
    update_irq();
}

uint32_t CanPs::read_word(uint32_t offset, bool side_effects) {
    if (offset >= kAfmr1 && offset < kAfmr1 + 32) {
        const uint32_t k = (offset - kAfmr1) / 8;
        return ((offset - kAfmr1) % 8 == 0) ? afmr_[k] : afir_[k];
    }
    switch (offset) {
        case kSrr:
            return srr_;
        case kMsr:
            return msr_;
        case kBrpr:
            return brpr_;
        case kBtr:
            return btr_;
        case kEcr:
        case kEsr:
            return 0;
        case kSr:
            return status();
        case kIsr:
            return isr_;
        case kIer:
            return ier_;
        case kWir:
            return wir_;
        case kAfr:
            return afr_;
        case kRxFifo:
        case kRxFifo + 4:
        case kRxFifo + 8:
            if (rx_fifo_.empty()) {
                return 0;
            }
            return offset == kRxFifo ? rx_fifo_.front().id
                                     : offset == kRxFifo + 4 ? rx_fifo_.front().dlc : rx_fifo_.front().data1;
        case kRxFifo + 12: {
            if (rx_fifo_.empty()) {
                if (side_effects) {
                    raise(kRxuflw);
                    update_irq();
                }
                return 0;
            }
            const uint32_t v = rx_fifo_.front().data2;
            if (side_effects) {
                rx_fifo_.pop_front();  // reading the last word takes the frame
                update_irq();
            }
            return v;
        }
        default:
            return 0;  // ICR, TCR and the transmit words are write-only
    }
}

uint32_t CanPs::read(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u, true), offset, size);
}

uint32_t CanPs::peek(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u, false), offset, size);
}

void CanPs::write(uint32_t offset, unsigned size, uint32_t value) {
    const uint32_t at = offset & ~3u;
    value = Word::merge(size == 4 ? 0 : read_word(at, false), offset, size, value);
    const bool config = mode() == Mode::Config;
    if (at >= kAfmr1 && at < kAfmr1 + 32) {
        const uint32_t k = (at - kAfmr1) / 8;
        ((at - kAfmr1) % 8 == 0 ? afmr_[k] : afir_[k]) = value;
        return;
    }
    switch (at) {
        case kSrr:
            if (value & kSrst) {
                soft_reset();
                update_irq();
                return;
            }
            srr_ = value & kCen;
            if (!config && mode() == Mode::Config) {
                in_flight_ = false;  // leaving the bus abandons a frame in progress
                tx_done_ = kNever;
            }
            start_next(now());
            break;
        case kMsr:
            if (config) {
                msr_ = value & (kSleep | kLback | kSnoop);
            } else if ((value & kSleep) == 0 && (msr_ & kSleep) != 0) {
                msr_ &= ~kSleep;  // sleep may be left while running
                start_next(now());
            } else if ((value & kSleep) != 0 && mode() == Mode::Normal) {
                msr_ |= kSleep;
            }
            break;
        case kBrpr:
        case kBtr:
            if (!config) {
                sim::model_gap::warn(timing_while_running, "{}: bit timing written while enabled: ignored", name());
                break;
            }
            (at == kBrpr ? brpr_ : btr_) = value & (at == kBrpr ? 0xFFu : 0x1FFu);
            break;
        case kIer:
            ier_ = value & kIrqMask;
            break;
        case kIcr:
            isr_ &= ~value;
            update_fifo_levels();  // a condition that still holds latches again
            break;
        case kTcr:
            if (value & 1u) {
                ts_anchor_ = now();
            }
            break;
        case kWir:
            wir_ = value & 0xFFFF;
            break;
        case kAfr:
            afr_ = value & 0xF;
            break;
        case kTxFifo:
            tx_stage_.id = value;
            break;
        case kTxFifo + 4:
            tx_stage_.dlc = value & 0xF0000000u;
            break;
        case kTxFifo + 8:
            tx_stage_.data1 = value;
            break;
        case kTxFifo + 12:
            tx_stage_.data2 = value;
            if (tx_fifo_.size() >= kFifo) {
                raise(kTxfll);
                break;
            }
            tx_fifo_.push_back(tx_stage_);
            isr_ &= ~kTxfemp;
            if (tx_fifo_.size() > ((wir_ >> 8) & 0xFF)) isr_ &= ~kTxfwmemp;
            if (tx_fifo_.size() >= kFifo) raise(kTxfll);
            start_next(now());
            break;
        case kTxHpb:
            hpb_stage_.id = value;
            break;
        case kTxHpb + 4:
            hpb_stage_.dlc = value & 0xF0000000u;
            break;
        case kTxHpb + 8:
            hpb_stage_.data1 = value;
            break;
        case kTxHpb + 12:
            hpb_stage_.data2 = value;
            if (hpb_full_) {
                raise(kTxbfll);
                break;
            }
            hpb_ = hpb_stage_;
            hpb_full_ = true;
            raise(kTxbfll);
            start_next(now());
            break;
        default:
            break;  // read-only
    }
    update_irq();
}

void CanPs::soft_reset() {
    srr_ = msr_ = brpr_ = btr_ = ier_ = afr_ = 0;
    wir_ = 0x3F3F;
    std::fill(std::begin(afmr_), std::end(afmr_), 0u);
    std::fill(std::begin(afir_), std::end(afir_), 0u);
    tx_stage_ = hpb_stage_ = hpb_ = flight_ = {};
    tx_fifo_.clear();
    rx_fifo_.clear();
    hpb_full_ = in_flight_ = false;
    tx_done_ = kNever;
    ts_anchor_ = now();
    isr_ = kTxfemp | kTxfwmemp;  // the transmit FIFO starts empty
}

void CanPs::reset() {
    soft_reset();
    level_ = false;
    irq.set(false, now());
}

void CanPs::save(std::vector<uint8_t>& out) const {
    for (uint32_t v : {srr_, msr_, brpr_, btr_, isr_, ier_, wir_, afr_}) {
        common::put_value(out, v);
    }
    for (unsigned k = 0; k < 4; ++k) {
        common::put_value(out, afmr_[k]);
        common::put_value(out, afir_[k]);
    }
    auto put_words = [&out](const Words& w) {
        for (uint32_t v : {w.id, w.dlc, w.data1, w.data2}) common::put_value(out, v);
    };
    for (const Words* w : {&tx_stage_, &hpb_stage_, &hpb_, &flight_}) put_words(*w);
    for (const auto* q : {&tx_fifo_, &rx_fifo_}) {
        common::put_value(out, static_cast<uint64_t>(q->size()));
        for (const Words& w : *q) put_words(w);
    }
    common::put_value(out, hpb_full_);
    common::put_value(out, in_flight_);
    common::put_value(out, tx_done_);
    common::put_value(out, ts_anchor_);
    common::put_value(out, level_);
    common::put_value(out, sent_);
    common::put_value(out, received_);
}

void CanPs::load(const uint8_t*& in) {
    for (uint32_t* v : {&srr_, &msr_, &brpr_, &btr_, &isr_, &ier_, &wir_, &afr_}) {
        common::get_value(in, *v);
    }
    for (unsigned k = 0; k < 4; ++k) {
        common::get_value(in, afmr_[k]);
        common::get_value(in, afir_[k]);
    }
    auto get_words = [&in](Words& w) {
        for (uint32_t* v : {&w.id, &w.dlc, &w.data1, &w.data2}) common::get_value(in, *v);
    };
    for (Words* w : {&tx_stage_, &hpb_stage_, &hpb_, &flight_}) get_words(*w);
    for (auto* q : {&tx_fifo_, &rx_fifo_}) {
        uint64_t n = 0;
        common::get_value(in, n);
        q->assign(size_t(n), Words{});
        for (Words& w : *q) get_words(w);
    }
    common::get_value(in, hpb_full_);
    common::get_value(in, in_flight_);
    common::get_value(in, tx_done_);
    common::get_value(in, ts_anchor_);
    common::get_value(in, level_);
    common::get_value(in, sent_);
    common::get_value(in, received_);
}

}  // namespace sim::zynq7000
