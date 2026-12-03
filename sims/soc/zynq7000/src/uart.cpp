#include "zynq7000/uart.h"

#include <algorithm>
#include <bit>

#include "common/model_gap.h"
#include "common/registers.h"
#include "common/snapshot_io.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

sim::model_gap::Once<1> channel_mode;

// Control register
constexpr uint32_t kRxReset = 1u << 0, kTxReset = 1u << 1, kRxEnable = 1u << 2, kRxDisable = 1u << 3,
                   kTxEnable = 1u << 4, kTxDisable = 1u << 5, kRestartTimeout = 1u << 6;
// Interrupt bits (ISR, IMR, IER, IDR)
constexpr uint32_t kIrqRxTrigger = 1u << 0, kIrqRxEmpty = 1u << 1, kIrqRxFull = 1u << 2, kIrqTxEmpty = 1u << 3,
                   kIrqTxFull = 1u << 4, kIrqRxOverflow = 1u << 5, kIrqTimeout = 1u << 8, kIrqTxTrigger = 1u << 10,
                   kIrqTxNearlyFull = 1u << 11, kIrqTxOverflow = 1u << 12;
constexpr uint32_t kIrqMask = 0x1FFF;
// Channel status register
constexpr uint32_t kSrRxTrigger = 1u << 0, kSrRxEmpty = 1u << 1, kSrRxFull = 1u << 2, kSrTxEmpty = 1u << 3,
                   kSrTxFull = 1u << 4, kSrTxTrigger = 1u << 13, kSrTxNearlyFull = 1u << 14;

}  // namespace

Uart::Uart(std::string name, uint64_t ref_hz) : MmioDevice(std::move(name), common::Timing::Timed), ref_hz_(ref_hz) {
    reset();
}

uint64_t Uart::bit_ticks() const {
    const uint32_t cd = baudgen_ & 0xFFFF;
    const uint32_t bdiv = bauddiv_ & 0xFF;
    if (cd == 0 || bdiv < 4 || !host || ref_hz_ == 0) {  // CD 0 stops the generator; BDIV below 4 is invalid
        return 0;
    }
    const uint64_t ref = (mr_ & 1) != 0 ? ref_hz_ / 8 : ref_hz_;
    // a bit is cd * (bdiv + 1) reference clocks
    return std::max<uint64_t>(1, host->hz() * cd * (bdiv + 1) / ref);
}

bool Uart::rx_enabled() const {
    return (cr_ & kRxEnable) != 0 && (cr_ & kRxDisable) == 0;
}

bool Uart::tx_enabled() const {
    return (cr_ & kTxEnable) != 0 && (cr_ & kTxDisable) == 0;
}

uint32_t Uart::status() const {
    const uint32_t rxwm = rxwm_ & 0x3F;
    const uint32_t txwm = txwm_ & 0x3F;
    uint32_t sr = 0;
    if (rxwm != 0 && rx_.size() >= rxwm) sr |= kSrRxTrigger;
    if (rx_.empty()) sr |= kSrRxEmpty;
    if (rx_.size() >= kFifo) sr |= kSrRxFull;
    if (tx_.empty()) sr |= kSrTxEmpty;
    if (tx_.size() >= kFifo) sr |= kSrTxFull;
    if (txwm != 0 && tx_.size() >= txwm) sr |= kSrTxTrigger;
    if (tx_.size() + 1 >= kFifo) sr |= kSrTxNearlyFull;
    return sr;
}

void Uart::update() {
    const uint32_t sr = status();
    // the FIFO conditions latch while they hold
    if (sr & kSrRxTrigger) isr_ |= kIrqRxTrigger;
    if (sr & kSrRxEmpty) isr_ |= kIrqRxEmpty;
    if (sr & kSrRxFull) isr_ |= kIrqRxFull;
    if (sr & kSrTxEmpty) isr_ |= kIrqTxEmpty;
    if (sr & kSrTxFull) isr_ |= kIrqTxFull;
    if (sr & kSrTxTrigger) isr_ |= kIrqTxTrigger;
    if (sr & kSrTxNearlyFull) isr_ |= kIrqTxNearlyFull;
    const bool level = (isr_ & imr_) != 0;
    if (level != level_) {
        level_ = level;
        irq.set(level, now());
    }
}

void Uart::drain_tx() {
    if (!tx_enabled()) {
        return;
    }
    while (!tx_.empty()) {
        const uint8_t b = tx_.front();
        tx_.pop_front();
        if (on_transmit) {
            on_transmit(b);
        }
    }
}

void Uart::receive(const std::vector<uint8_t>& bytes) {
    const bool idle = line_.empty();
    line_.insert(line_.end(), bytes.begin(), bytes.end());
    if (idle && !line_.empty()) {
        const uint64_t bit = bit_ticks();
        line_next_ = now() + (bit != 0 ? 10 * bit : 1);
        if (host) {
            host->reschedule(line_next_);
        }
    }
}

uint64_t Uart::next_event() const {
    return std::min(line_next_, timeout_at_);
}

void Uart::sync(uint64_t t) {
    while (line_next_ <= t || timeout_at_ <= t) {
        if (line_next_ <= timeout_at_) {
            const uint64_t at = line_next_;
            const uint8_t b = line_.front();
            line_.pop_front();
            if (rx_enabled()) {
                if (rx_.size() < kFifo) {
                    rx_.push_back(b);
                } else {
                    isr_ |= kIrqRxOverflow;
                }
                const uint64_t bit = bit_ticks();
                const uint32_t timeout = rxtout_ & 0xFF;
                timeout_at_ = (bit != 0 && timeout != 0) ? at + 4 * uint64_t(timeout) * bit : kNever;
            }
            const uint64_t bit = bit_ticks();
            line_next_ = line_.empty() ? kNever : at + (bit != 0 ? 10 * bit : 1);
        } else {
            isr_ |= kIrqTimeout;
            timeout_at_ = kNever;
        }
        update();
    }
}

uint32_t Uart::read_word(uint32_t offset, bool side_effects) {
    switch (offset) {
        case 0x00:
            return cr_;
        case 0x04:
            return mr_;
        case 0x10:
            return imr_;
        case 0x14:
            return isr_;
        case 0x18:
            return baudgen_;
        case 0x1C:
            return rxtout_;
        case 0x20:
            return rxwm_;
        case 0x24:
            return modemcr_;
        case 0x28:
            return 0x10;  // modem status: CTS asserted
        case 0x2C:
            return status();
        case 0x30: {
            if (rx_.empty()) {
                return 0;
            }
            const uint8_t b = rx_.front();
            if (side_effects) {
                rx_.pop_front();
                update();
            }
            return b;
        }
        case 0x34:
            return bauddiv_;
        case 0x38:
            return flowdel_;
        case 0x44:
            return txwm_;
        default:
            return 0;
    }
}

uint32_t Uart::read(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u, true), offset, size);
}

uint32_t Uart::peek(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u, false), offset, size);
}

void Uart::write(uint32_t offset, unsigned size, uint32_t value) {
    const uint32_t at = offset & ~3u;
    if (at == 0x30) {  // the FIFO register is bits 7:0: a write of any size sends one character
        if (tx_.size() < kFifo) {
            tx_.push_back(static_cast<uint8_t>(Word::merge(0, offset, size, value)));
        } else {
            isr_ |= kIrqTxOverflow;
        }
        drain_tx();
        update();
        return;
    }
    value = Word::merge(size == 4 ? 0 : read_word(at, false), offset, size, value);
    switch (at) {
        case 0x00:
            if (value & kRxReset) {
                rx_.clear();
                timeout_at_ = kNever;
            }
            if (value & kTxReset) {
                tx_.clear();
            }
            if (value & kRestartTimeout) {
                timeout_at_ = kNever;
            }
            cr_ = value & 0x1FC;  // the reset and restart bits self-clear
            drain_tx();
            break;
        case 0x04:
            mr_ = value & 0x3FF;
            if (((mr_ >> 8) & 3) != 0) {
                sim::model_gap::warn(channel_mode, "{}: channel mode {} (echo/loopback) runs as normal", name(),
                                     (mr_ >> 8) & 3);
            }
            break;
        case 0x08:
            imr_ |= value & kIrqMask;
            break;
        case 0x0C:
            imr_ &= ~value;
            break;
        case 0x14:
            isr_ &= ~value;
            break;
        case 0x18:
            baudgen_ = value & 0xFFFF;
            break;
        case 0x1C:
            rxtout_ = value & 0xFF;
            break;
        case 0x20:
            rxwm_ = value & 0x3F;
            break;
        case 0x24:
            modemcr_ = value & 0x23;
            break;
        case 0x34:
            bauddiv_ = value & 0xFF;
            break;
        case 0x38:
            flowdel_ = value & 0x3F;
            break;
        case 0x44:
            txwm_ = value & 0x3F;
            break;
        default:
            break;
    }
    update();
}

void Uart::reset() {
    cr_ = kRxDisable | kTxDisable | (1u << 8);  // 0x128
    mr_ = 0;
    imr_ = 0;
    isr_ = 0;
    baudgen_ = 0x28B;
    rxtout_ = 0;
    rxwm_ = 0x20;
    modemcr_ = 0;
    bauddiv_ = 0xF;
    flowdel_ = 0;
    txwm_ = 0x20;
    rx_.clear();
    tx_.clear();
    line_.clear();
    line_next_ = kNever;
    timeout_at_ = kNever;
    level_ = false;
    isr_ = 0;
    // status latches from here on: the FIFOs start empty
    const uint32_t sr = status();
    if (sr & kSrRxEmpty) isr_ |= kIrqRxEmpty;
    if (sr & kSrTxEmpty) isr_ |= kIrqTxEmpty;
}

void Uart::save(std::vector<uint8_t>& out) const {
    for (uint32_t v : {cr_, mr_, imr_, isr_, baudgen_, rxtout_, rxwm_, modemcr_, bauddiv_, flowdel_, txwm_}) {
        common::put_value(out, v);
    }
    for (const auto* q : {&rx_, &tx_, &line_}) {
        common::put_value(out, static_cast<uint64_t>(q->size()));
        for (uint8_t b : *q) {
            out.push_back(b);
        }
    }
    common::put_value(out, line_next_);
    common::put_value(out, timeout_at_);
    common::put_value(out, level_);
}

void Uart::load(const uint8_t*& in) {
    for (uint32_t* v : {&cr_, &mr_, &imr_, &isr_, &baudgen_, &rxtout_, &rxwm_, &modemcr_, &bauddiv_, &flowdel_,
                        &txwm_}) {
        common::get_value(in, *v);
    }
    for (auto* q : {&rx_, &tx_, &line_}) {
        uint64_t n = 0;
        common::get_value(in, n);
        q->assign(in, in + n);
        in += n;
    }
    common::get_value(in, line_next_);
    common::get_value(in, timeout_at_);
    common::get_value(in, level_);
}

}  // namespace sim::zynq7000
