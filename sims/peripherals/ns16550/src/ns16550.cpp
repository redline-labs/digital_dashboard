#include "ns16550/ns16550.h"

#include <algorithm>

#include "common/snapshot_io.h"

namespace sim::peripherals {

namespace {

// IER
constexpr uint8_t kIerRx = 1u << 0, kIerThre = 1u << 1, kIerLine = 1u << 2, kIerModem = 1u << 3;
// LCR
constexpr uint8_t kDlab = 1u << 7;
// MCR
constexpr uint8_t kLoopback = 1u << 4;
// LSR
constexpr uint8_t kDataReady = 1u << 0, kOverrun = 1u << 1, kThrEmpty = 1u << 5, kTxEmpty = 1u << 6;
// IIR identifications
constexpr uint8_t kNone = 0x01, kLineStatus = 0x06, kRxData = 0x04, kCharTimeout = 0x0C, kThre = 0x02, kModem = 0x00;

}  // namespace

Ns16550::Ns16550(std::string name, uint64_t ref_hz, unsigned stride)
    : MmioDevice(std::move(name), common::Timing::Timed), ref_hz_(ref_hz), stride_(stride == 0 ? 1 : stride) {
    reset();
}

uint64_t Ns16550::char_ticks() const {
    const uint32_t divisor = uint32_t(dlm_) << 8 | dll_;
    if (divisor == 0 || ref_hz_ == 0 || !host) {
        return 0;
    }
    // ten bits of sixteen reference clocks each, per divisor count
    return std::max<uint64_t>(1, host->hz() * 160 * divisor / ref_hz_);
}

size_t Ns16550::trigger() const {
    if (!fifo()) {
        return 1;
    }
    constexpr size_t kLevels[] = {1, 4, 8, 14};
    return kLevels[(fcr_ >> 6) & 3];
}

uint8_t Ns16550::lsr() const {
    uint8_t v = kThrEmpty | kTxEmpty;  // transmit is immediate
    if (!rx_.empty()) v |= kDataReady;
    if (overrun_) v |= kOverrun;
    return v;
}

uint8_t Ns16550::iir() const {
    uint8_t id = kNone;
    const uint8_t msr_inputs = (mcr_ & kLoopback) != 0 ? msr_delta_ : 0;
    if ((ier_ & kIerLine) != 0 && overrun_) {
        id = kLineStatus;
    } else if ((ier_ & kIerRx) != 0 && rx_.size() >= trigger()) {
        id = kRxData;
    } else if ((ier_ & kIerRx) != 0 && timeout_ && !rx_.empty()) {
        id = kCharTimeout;
    } else if ((ier_ & kIerThre) != 0 && thre_pending_) {
        id = kThre;
    } else if ((ier_ & kIerModem) != 0 && msr_inputs != 0) {
        id = kModem;
    }
    return static_cast<uint8_t>(id | (fifo() ? 0xC0 : 0));
}

void Ns16550::update() {
    const bool level = (iir() & 1) == 0;
    if (level != level_) {
        level_ = level;
        irq.set(level, now());
    }
}

void Ns16550::arrive(uint8_t byte, uint64_t at) {
    if (rx_.size() < (fifo() ? kFifo : 1)) {
        rx_.push_back(byte);
    } else {
        overrun_ = true;
    }
    const uint64_t c = char_ticks();
    timeout_ = false;
    timeout_at_ = fifo() && c != 0 ? at + 4 * c : kNever;
}

void Ns16550::receive(const std::vector<uint8_t>& bytes) {
    const bool idle = line_.empty();
    line_.insert(line_.end(), bytes.begin(), bytes.end());
    if (idle && !line_.empty()) {
        const uint64_t c = char_ticks();
        line_next_ = now() + (c != 0 ? c : 1);
        if (host) {
            host->reschedule(line_next_);
        }
    }
}

uint64_t Ns16550::next_event() const {
    return std::min(line_next_, timeout_at_);
}

void Ns16550::sync(uint64_t t) {
    while (line_next_ <= t || timeout_at_ <= t) {
        if (line_next_ <= timeout_at_) {
            const uint64_t at = line_next_;
            const uint8_t b = line_.front();
            line_.pop_front();
            if ((mcr_ & kLoopback) == 0) {  // in loopback the receiver hears only the transmitter
                arrive(b, at);
            }
            const uint64_t c = char_ticks();
            line_next_ = line_.empty() ? kNever : at + (c != 0 ? c : 1);
        } else {
            timeout_ = true;
            timeout_at_ = kNever;
        }
        update();
    }
}

uint8_t Ns16550::read_reg(unsigned index, bool side_effects) {
    const bool dlab = (lcr_ & kDlab) != 0;
    switch (index) {
        case 0: {
            if (dlab) return dll_;
            if (rx_.empty()) return 0;
            const uint8_t b = rx_.front();
            if (side_effects) {
                rx_.pop_front();
                timeout_ = false;
                const uint64_t c = char_ticks();
                timeout_at_ = !rx_.empty() && fifo() && c != 0 ? now() + 4 * c : kNever;
            }
            return b;
        }
        case 1:
            return dlab ? dlm_ : ier_;
        case 2: {
            const uint8_t v = iir();
            if (side_effects && (v & 0x0F) == kThre) {
                thre_pending_ = false;  // reading IIR with THRE the source clears it
            }
            return v;
        }
        case 3:
            return lcr_;
        case 4:
            return mcr_;
        case 5: {
            const uint8_t v = lsr();
            if (side_effects) overrun_ = false;
            return v;
        }
        case 6: {
            uint8_t inputs = 0x30;  // CTS and DSR asserted
            if ((mcr_ & kLoopback) != 0) {
                // loopback: RTS->CTS, DTR->DSR, OUT1->RI, OUT2->DCD
                inputs = static_cast<uint8_t>(((mcr_ & 0x02) << 3) | ((mcr_ & 0x01) << 5) | ((mcr_ & 0x04) << 4) |
                                              ((mcr_ & 0x08) << 4));
            }
            const uint8_t v = static_cast<uint8_t>(inputs | msr_delta_);
            if (side_effects) msr_delta_ = 0;
            return v;
        }
        case 7:
            return scr_;
        default:
            return 0;
    }
}

void Ns16550::write_reg(unsigned index, uint8_t value) {
    const bool dlab = (lcr_ & kDlab) != 0;
    switch (index) {
        case 0:
            if (dlab) {
                dll_ = value;
            } else if ((mcr_ & kLoopback) != 0) {
                arrive(value, now());
                thre_pending_ = true;
            } else {
                if (on_transmit) on_transmit(value);
                thre_pending_ = true;
            }
            break;
        case 1:
            if (dlab) {
                dlm_ = value;
            } else {
                // enabling THRE with THR empty raises it at once
                if ((value & kIerThre) != 0 && (ier_ & kIerThre) == 0) thre_pending_ = true;
                ier_ = value & 0x0F;
            }
            break;
        case 2:
            if ((value & 0x02) != 0) {
                rx_.clear();
                timeout_ = false;
                timeout_at_ = kNever;
            }
            fcr_ = value & 0xC9;  // the reset bits self-clear
            break;
        case 3:
            lcr_ = value;
            break;
        case 4: {
            const uint8_t was = mcr_;
            mcr_ = value & 0x1F;
            if (((was ^ mcr_) & kLoopback) == 0 && (mcr_ & kLoopback) != 0) {
                // a change on the looped-back lines shows in MSR's delta bits
                if (((was ^ mcr_) & 0x02) != 0) msr_delta_ |= 0x01;
                if (((was ^ mcr_) & 0x01) != 0) msr_delta_ |= 0x02;
                if (((was ^ mcr_) & 0x08) != 0) msr_delta_ |= 0x08;
            }
            break;
        }
        case 7:
            scr_ = value;
            break;
        default:
            break;  // LSR and MSR are read-only
    }
}

uint32_t Ns16550::read(uint32_t offset, unsigned size) {
    (void)size;
    const uint8_t v = read_reg(offset / stride_, true);
    update();
    return v;
}

uint32_t Ns16550::peek(uint32_t offset, unsigned size) {
    (void)size;
    return read_reg(offset / stride_, false);
}

void Ns16550::write(uint32_t offset, unsigned size, uint32_t value) {
    (void)size;
    write_reg(offset / stride_, static_cast<uint8_t>(value));
    update();
}

void Ns16550::reset() {
    ier_ = fcr_ = lcr_ = mcr_ = scr_ = dll_ = dlm_ = 0;
    overrun_ = thre_pending_ = timeout_ = level_ = false;
    msr_delta_ = 0;
    rx_.clear();
    line_.clear();
    line_next_ = timeout_at_ = kNever;
}

void Ns16550::save(std::vector<uint8_t>& out) const {
    for (uint8_t v : {ier_, fcr_, lcr_, mcr_, scr_, dll_, dlm_, msr_delta_}) common::put_value(out, v);
    for (bool v : {overrun_, thre_pending_, timeout_, level_}) common::put_value(out, v);
    for (const auto* q : {&rx_, &line_}) {
        common::put_value(out, static_cast<uint64_t>(q->size()));
        out.insert(out.end(), q->begin(), q->end());
    }
    common::put_value(out, line_next_);
    common::put_value(out, timeout_at_);
}

void Ns16550::load(const uint8_t*& in) {
    for (uint8_t* v : {&ier_, &fcr_, &lcr_, &mcr_, &scr_, &dll_, &dlm_, &msr_delta_}) common::get_value(in, *v);
    for (bool* v : {&overrun_, &thre_pending_, &timeout_, &level_}) common::get_value(in, *v);
    for (auto* q : {&rx_, &line_}) {
        uint64_t n = 0;
        common::get_value(in, n);
        q->assign(in, in + n);
        in += n;
    }
    common::get_value(in, line_next_);
    common::get_value(in, timeout_at_);
}

}  // namespace sim::peripherals
