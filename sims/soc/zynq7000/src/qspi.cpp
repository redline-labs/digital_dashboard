#include "zynq7000/qspi.h"

#include <algorithm>
#include <bit>

#include "common/model_gap.h"
#include "common/registers.h"
#include "common/snapshot_io.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

sim::model_gap::Once<1> two_memories;
sim::model_gap::Once<1> big_endian;
sim::model_gap::Once<1> no_flash;

constexpr uint32_t kCr = 0x00, kIsr = 0x04, kIer = 0x08, kIdr = 0x0C, kImr = 0x10, kEn = 0x14, kDelay = 0x18,
                   kTxd0 = 0x1C, kRxd = 0x20, kIdle = 0x24, kTxThres = 0x28, kRxThres = 0x2C, kGpio = 0x30,
                   kLoopback = 0x38, kTxd1 = 0x80, kTxd2 = 0x84, kTxd3 = 0x88, kLqspiCfg = 0xA0, kLqspiSts = 0xA4,
                   kModId = 0xFC;
// configuration
constexpr uint32_t kEndian = 1u << 26, kManualStart = 1u << 16, kManualStartEnable = 1u << 15,
                   kManualCs = 1u << 14, kPcs = 1u << 10;
// interrupt status
constexpr uint32_t kRxOverflow = 1u << 0, kTxNotFull = 1u << 2, kTxFull = 1u << 3, kRxNotEmpty = 1u << 4,
                   kRxFull = 1u << 5, kTxUnderflow = 1u << 6;
constexpr uint32_t kSticky = kRxOverflow | kTxUnderflow | (1u << 1);
constexpr uint32_t kIrqMask = 0x7F;
// linear configuration
constexpr uint32_t kTwoMemories = 1u << 30;

}  // namespace

Qspi::Qspi() : MmioDevice("qspi") {
    reset();
}

bool Qspi::manual_cs() const {
    return (cr_ & kManualCs) != 0;
}

uint32_t Qspi::status() const {
    uint32_t s = isr_ & kSticky;
    if (tx_.size() < std::max<uint32_t>(tx_thres_, 1)) s |= kTxNotFull;
    if (tx_.size() >= kFifo) s |= kTxFull;
    if (!rx_.empty() && rx_.size() >= std::max<uint32_t>(rx_thres_, 1)) s |= kRxNotEmpty;
    if (rx_.size() >= kFifo) s |= kRxFull;
    return s;
}

void Qspi::update() {
    const bool level = (status() & imr_) != 0 && en_ != 0;
    if (level != level_) {
        level_ = level;
        irq.set(level, host ? host->now() : 0);
    }
}

void Qspi::select(bool selected) {
    if (selected == selected_) {
        return;
    }
    selected_ = selected;
    if (flash) {
        flash->select(selected);
    }
}

void Qspi::shift() {
    if ((en_ & 1) == 0 || tx_.empty()) {
        return;
    }
    if (!flash) {
        sim::model_gap::warn(no_flash, "qspi: no flash on chip select 0: reads return 0xFF");
    }
    const bool automatic = !manual_cs();
    if (automatic) {
        select(true);
    }
    while (!tx_.empty()) {
        const Entry e = tx_.front();
        tx_.pop_front();
        uint32_t in = 0;
        for (unsigned k = 0; k < e.bytes; ++k) {
            const auto out = static_cast<uint8_t>(e.word >> (8 * k));
            const uint8_t b = flash && selected_ ? flash->exchange(out) : 0xFF;
            in |= uint32_t(b) << (8 * k);
        }
        in <<= 8 * (4 - e.bytes);  // a part word leaves the shift register at its top end
        if (rx_.size() < kFifo) {
            rx_.push_back(in);
        } else {
            isr_ |= kRxOverflow;
        }
    }
    if (automatic) {
        select(false);
    }
}

void Qspi::push(uint32_t word, uint8_t bytes) {
    if (tx_.size() < kFifo) {
        tx_.push_back({word, bytes});
    }
    if ((cr_ & kManualStartEnable) == 0) {
        shift();
    }
}

uint32_t Qspi::read_word(uint32_t offset, bool side_effects) {
    switch (offset) {
        case kCr:
            return cr_;
        case kIsr:
            return status();
        case kImr:
            return imr_;
        case kEn:
            return en_;
        case kDelay:
            return delay_;
        case kRxd: {
            if (rx_.empty()) {
                return 0;
            }
            const uint32_t w = rx_.front();
            if (side_effects) {
                rx_.pop_front();
                update();
            }
            return w;
        }
        case kIdle:
            return idle_;
        case kTxThres:
            return tx_thres_;
        case kRxThres:
            return rx_thres_;
        case kGpio:
            return gpio_;
        case kLoopback:
            return loopback_;
        case kLqspiCfg:
            return lqspi_cfg_;
        case kLqspiSts:
            return 0;
        case kModId:
            return 0x01090101;
        default:
            return 0;
    }
}

uint32_t Qspi::read(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u, true), offset, size);
}

uint32_t Qspi::peek(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u, false), offset, size);
}

void Qspi::write(uint32_t offset, unsigned size, uint32_t value) {
    const uint32_t at = offset & ~3u;
    const bool fifo = at == kTxd0 || at == kTxd1 || at == kTxd2 || at == kTxd3;
    value = Word::merge(size == 4 || fifo ? 0 : read_word(at, false), offset, size, value);
    switch (at) {
        case kCr:
            cr_ = value & ~kManualStart;  // MAN_START_COM is write-only
            if ((cr_ & kEndian) != 0) {
                sim::model_gap::warn(big_endian, "qspi: big-endian FIFO order is not modelled");
            }
            if (manual_cs()) {
                select((cr_ & kPcs) == 0);
            }
            if ((value & kManualStart) != 0 && (cr_ & kManualStartEnable) != 0) {
                shift();
            }
            break;
        case kIsr:
            isr_ &= ~value;
            break;
        case kIer:
            imr_ |= value & kIrqMask;
            break;
        case kIdr:
            imr_ &= ~(value & kIrqMask);
            break;
        case kEn:
            en_ = value & 1;
            if (en_ == 0) {
                select(false);
            } else if ((cr_ & kManualStartEnable) == 0) {
                shift();
            }
            break;
        case kDelay:
            delay_ = value;
            break;
        case kTxd0:
            push(value, 4);
            break;
        case kTxd1:
            push(value, 1);
            break;
        case kTxd2:
            push(value, 2);
            break;
        case kTxd3:
            push(value, 3);
            break;
        case kIdle:
            idle_ = value & 0xFF;
            break;
        case kTxThres:
            tx_thres_ = value & 0x3F;
            break;
        case kRxThres:
            rx_thres_ = value & 0x3F;
            break;
        case kGpio:
            gpio_ = value & 1;
            break;
        case kLoopback:
            loopback_ = value & 0x3F;
            break;
        case kLqspiCfg:
            lqspi_cfg_ = value;
            if ((value & kTwoMemories) != 0) {
                sim::model_gap::warn(two_memories, "qspi: a second flash (dual-parallel or stacked) is not modelled");
            }
            break;
        default:
            break;
    }
    update();
}

void Qspi::reset() {
    cr_ = 0x80020000;
    isr_ = 0;
    imr_ = 0;
    en_ = 0;
    delay_ = 0;
    idle_ = 0xFF;
    tx_thres_ = rx_thres_ = 1;
    gpio_ = 1;
    loopback_ = 0x33;
    lqspi_cfg_ = 0x03A002EB;
    tx_.clear();
    rx_.clear();
    select(false);
    level_ = false;
}

void Qspi::save(std::vector<uint8_t>& out) const {
    for (uint32_t v : {cr_, isr_, imr_, en_, delay_, idle_, tx_thres_, rx_thres_, gpio_, loopback_, lqspi_cfg_}) {
        common::put_value(out, v);
    }
    common::put_value(out, static_cast<uint64_t>(tx_.size()));
    for (const Entry& e : tx_) {
        common::put_value(out, e.word);
        common::put_value(out, e.bytes);
    }
    common::put_value(out, static_cast<uint64_t>(rx_.size()));
    for (uint32_t w : rx_) common::put_value(out, w);
    common::put_value(out, selected_);
    common::put_value(out, level_);
    common::put_value(out, flash != nullptr);
    if (flash) flash->save(out);
}

void Qspi::load(const uint8_t*& in) {
    for (uint32_t* v : {&cr_, &isr_, &imr_, &en_, &delay_, &idle_, &tx_thres_, &rx_thres_, &gpio_, &loopback_,
                        &lqspi_cfg_}) {
        common::get_value(in, *v);
    }
    uint64_t n = 0;
    common::get_value(in, n);
    tx_.clear();
    for (uint64_t k = 0; k < n; ++k) {
        Entry e{};
        common::get_value(in, e.word);
        common::get_value(in, e.bytes);
        tx_.push_back(e);
    }
    common::get_value(in, n);
    rx_.clear();
    for (uint64_t k = 0; k < n; ++k) {
        uint32_t w = 0;
        common::get_value(in, w);
        rx_.push_back(w);
    }
    bool was_selected = false, had_flash = false;
    common::get_value(in, was_selected);
    common::get_value(in, level_);
    common::get_value(in, had_flash);
    if (had_flash && flash) flash->load(in);
    selected_ = false;  // the part was deselected by its own load; select it again as the snapshot had it
    if (was_selected) select(true);
}

}  // namespace sim::zynq7000
