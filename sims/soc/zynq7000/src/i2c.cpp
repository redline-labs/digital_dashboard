#include "zynq7000/i2c.h"

#include <bit>

#include "common/model_gap.h"
#include "common/registers.h"
#include "common/snapshot_io.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

sim::model_gap::Once<1> slave_mode;
sim::model_gap::Once<1> ten_bit;
sim::model_gap::Once<256> absent;

constexpr uint32_t kCr = 0x00, kSr = 0x04, kAddr = 0x08, kData = 0x0C, kIsr = 0x10, kTransSize = 0x14,
                   kPause = 0x18, kTimeout = 0x1C, kImr = 0x20, kIer = 0x24, kIdr = 0x28;
// control
constexpr uint32_t kRead = 1u << 0, kMaster = 1u << 1, kNormalAddress = 1u << 2, kHold = 1u << 4,
                   kClearFifo = 1u << 6;
// status
constexpr uint32_t kRxValid = 1u << 5, kTxValid = 1u << 6, kBusActive = 1u << 8;
// interrupts
constexpr uint32_t kComplete = 1u << 0, kMoreData = 1u << 1, kNack = 1u << 2, kTxOverflow = 1u << 6,
                   kRxUnderflow = 1u << 7;
constexpr uint32_t kIrqMask = 0x2FF;

}  // namespace

I2c::I2c(std::string name) : MmioDevice(std::move(name)) {
    reset();
}

void I2c::update() {
    const bool level = (isr_ & ~imr_ & kIrqMask) != 0;
    if (level != level_) {
        level_ = level;
        irq.set(level, host ? host->now() : 0);
    }
}

void I2c::nack() {
    if (active_) {
        active_->stop();
    }
    active_ = nullptr;
    remaining_ = 0;
    tx_.clear();
    isr_ |= kNack;
}

void I2c::finish() {
    // the FIFO ran dry: COMP, and a STOP unless the bus is held
    isr_ |= kComplete;
    if ((cr_ & kHold) == 0 && active_) {
        active_->stop();
        active_ = nullptr;
    }
}

void I2c::send() {
    while (active_ && !tx_.empty()) {
        const uint8_t b = tx_.front();
        tx_.pop_front();
        if (!active_->write(b)) {
            nack();
            return;
        }
    }
    if (active_) {
        finish();
    }
}

void I2c::receive() {
    while (active_ && remaining_ > 0 && rx_.size() < kFifo) {
        rx_.push_back(active_->read(remaining_ == 1));
        --remaining_;
    }
    trans_size_ = remaining_;
    if (remaining_ == 0 && active_) {
        finish();
    } else if (rx_.size() >= kFifo) {
        isr_ |= kMoreData;
    }
}

void I2c::begin() {
    if ((cr_ & kMaster) == 0) {
        sim::model_gap::warn(slave_mode, "{}: slave mode is not modelled", name());
        return;
    }
    if ((cr_ & kNormalAddress) == 0) {
        sim::model_gap::warn(ten_bit, "{}: 10-bit addressing is not modelled (the low 7 bits are used)", name());
    }
    const auto address = static_cast<uint8_t>(addr_ & 0x7F);
    reading_ = (cr_ & kRead) != 0;
    common::I2cTarget* t = bus.at(address);
    if (active_ && active_ != t) {
        active_->stop();  // a held bus, readdressed to another part: a repeated START there
    }
    active_ = t;
    if (!t || !t->start(reading_)) {
        if (!t && !reported_.test(address)) {
            reported_.set(address);
            sim::model_gap::warn(absent, address, "{}: nothing at address 0x{:02x} (NACK)", name(), address);
        }
        active_ = t;
        nack();
        return;
    }
    if (reading_) {
        // A read clocks bytes while the transfer size is not zero, and the hardware is slow enough that a driver may
        // write the size just after the address: a read addressed with none waits for it rather than completing empty.
        remaining_ = trans_size_ & 0xFF;
        if (remaining_ > 0) {
            receive();
        }
    } else {
        send();
    }
}

uint32_t I2c::read_word(uint32_t offset, bool side_effects) {
    switch (offset) {
        case kCr:
            return cr_;
        case kSr: {
            uint32_t sr = 0;
            if (!rx_.empty()) sr |= kRxValid;
            if (!tx_.empty()) sr |= kTxValid;
            if (active_) sr |= kBusActive;
            return sr;
        }
        case kAddr:
            return addr_;
        case kData: {
            if (rx_.empty()) {
                if (side_effects) {
                    isr_ |= kRxUnderflow;
                    update();
                }
                return 0;
            }
            const uint8_t b = rx_.front();
            if (side_effects) {
                rx_.pop_front();
                if (remaining_ > 0) {
                    receive();
                }
                update();
            }
            return b;
        }
        case kIsr:
            return isr_;
        case kTransSize:
            return trans_size_;
        case kPause:
            return pause_;
        case kTimeout:
            return timeout_;
        case kImr:
            return imr_;
        default:
            return 0;
    }
}

uint32_t I2c::read(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u, true), offset, size);
}

uint32_t I2c::peek(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u, false), offset, size);
}

void I2c::write(uint32_t offset, unsigned size, uint32_t value) {
    const uint32_t at = offset & ~3u;
    value = Word::merge(size == 4 || at == kData ? 0 : read_word(at, false), offset, size, value);
    switch (at) {
        case kCr: {
            const bool held = (cr_ & kHold) != 0;
            cr_ = value & 0xFF7F & ~kClearFifo;  // CLR_FIFO clears itself
            if ((value & kClearFifo) != 0) {
                tx_.clear();
                rx_.clear();
                trans_size_ = 0;
                remaining_ = 0;
            }
            if (held && (cr_ & kHold) == 0 && active_ && tx_.empty() && remaining_ == 0) {
                active_->stop();  // HOLD released after the last byte: the STOP goes now
                active_ = nullptr;
            }
            break;
        }
        case kAddr:
            addr_ = value & 0x3FF;
            begin();
            break;
        case kData:
            if (tx_.size() < kFifo) {
                tx_.push_back(static_cast<uint8_t>(value));
            } else {
                isr_ |= kTxOverflow;
            }
            if (active_ && !reading_) {
                send();  // a held write: the byte goes as it arrives
            }
            break;
        case kIsr:
            isr_ &= ~value;
            break;
        case kTransSize:
            trans_size_ = value & 0xFF;
            if (active_ && reading_ && remaining_ == 0 && trans_size_ > 0) {
                remaining_ = trans_size_;  // the read addressed before its size: it starts now
                receive();
            }
            break;
        case kPause:
            pause_ = value & 0xF;
            break;
        case kTimeout:
            timeout_ = value & 0xFF;
            break;
        case kIer:
            imr_ &= ~(value & kIrqMask);
            break;
        case kIdr:
            imr_ |= value & kIrqMask;
            break;
        default:
            break;
    }
    update();
}

void I2c::reset() {
    cr_ = isr_ = addr_ = trans_size_ = pause_ = 0;
    imr_ = kIrqMask;
    timeout_ = 0x1F;
    tx_.clear();
    rx_.clear();
    if (active_) active_->stop();
    active_ = nullptr;
    reading_ = false;
    remaining_ = 0;
    level_ = false;
}

void I2c::save(std::vector<uint8_t>& out) const {
    for (uint32_t v : {cr_, isr_, imr_, addr_, trans_size_, pause_, timeout_, remaining_}) common::put_value(out, v);
    for (const auto* q : {&tx_, &rx_}) {
        common::put_value(out, static_cast<uint64_t>(q->size()));
        out.insert(out.end(), q->begin(), q->end());
    }
    common::put_value(out, reading_);
    common::put_value(out, level_);
    // the addressed part is not saved: a snapshot is taken between transfers, or restores to a bus that is free
}

void I2c::load(const uint8_t*& in) {
    for (uint32_t* v : {&cr_, &isr_, &imr_, &addr_, &trans_size_, &pause_, &timeout_, &remaining_}) {
        common::get_value(in, *v);
    }
    for (auto* q : {&tx_, &rx_}) {
        uint64_t n = 0;
        common::get_value(in, n);
        q->assign(in, in + n);
        in += n;
    }
    common::get_value(in, reading_);
    common::get_value(in, level_);
    active_ = nullptr;
    remaining_ = 0;
}

}  // namespace sim::zynq7000
