#include "mc9s12p/mscan.h"

#include <algorithm>
#include <span>

#include <spdlog/spdlog.h>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "hcs12/machine.h"

namespace sim::mc9s12p {

namespace {

constexpr uint16_t kCtl0 = 0x00;
constexpr uint16_t kCtl1 = 0x01;
constexpr uint16_t kBtr0 = 0x02;
constexpr uint16_t kBtr1 = 0x03;
constexpr uint16_t kRflg = 0x04;
constexpr uint16_t kRier = 0x05;
constexpr uint16_t kTflg = 0x06;
constexpr uint16_t kTier = 0x07;
constexpr uint16_t kTarq = 0x08;
constexpr uint16_t kTaak = 0x09;
constexpr uint16_t kTbsel = 0x0A;
constexpr uint16_t kIdac = 0x0B;
constexpr uint16_t kMisc = 0x0D;
constexpr uint16_t kIdar0 = 0x10;
constexpr uint16_t kIdmr0 = 0x14;
constexpr uint16_t kIdar4 = 0x18;
constexpr uint16_t kIdmr4 = 0x1C;
constexpr uint16_t kFilters = 0x10;
constexpr uint16_t kRxWindow = 0x20;
constexpr uint16_t kTxWindow = 0x30;

constexpr hcs12::DeviceRegister kRegisters[] = {
    {"CTL0", kCtl0}, {"CTL1", kCtl1}, {"BTR0", kBtr0},   {"BTR1", kBtr1}, {"RFLG", kRflg},      {"RIER", kRier},      {"TFLG", kTflg},
    {"TIER", kTier}, {"TARQ", kTarq}, {"TAAK", kTaak},   {"TBSEL", kTbsel}, {"IDAC", kIdac},    {"RXERR", 0x0E},      {"TXERR", 0x0F},
    {"IDAR0", kIdar0}, {"IDMR0", kIdmr0}, {"IDAR4", kIdar4}, {"IDMR4", kIdmr4}, {"RXIDR0", kRxWindow}, {"TXIDR0", kTxWindow}};

// CTL0
constexpr uint8_t kRxfrm = 0x80;
constexpr uint8_t kSynch = 0x10;
constexpr uint8_t kTime = 0x08;
constexpr uint8_t kWupe = 0x04;
constexpr uint8_t kSlprq = 0x02;
constexpr uint8_t kInitrq = 0x01;
// CTL1
constexpr uint8_t kCane = 0x80;
constexpr uint8_t kClksrc = 0x40;
constexpr uint8_t kLoopb = 0x20;
constexpr uint8_t kListen = 0x10;
constexpr uint8_t kSlpak = 0x02;
constexpr uint8_t kInitak = 0x01;
// RFLG and RIER
constexpr uint8_t kWupif = 0x80;
constexpr uint8_t kCscif = 0x40;
constexpr uint8_t kOvrif = 0x02;
constexpr uint8_t kRxf = 0x01;

constexpr uint8_t kAllBuffers = 0x07;

model_gap::Once<1> no_oscillator;
model_gap::Once<1> time_stamps;

}  // namespace

std::span<const hcs12::DeviceRegister> Mscan::registers() const {
    return kRegisters;
}

void Mscan::attach(common::CanBus& bus) {
    bus_ = &bus;
    bus.attach(*this);
}

bool Mscan::on_bus() const {
    return (regs_[kCtl1] & kCane) != 0 && (regs_[kCtl1] & kInitak) == 0;
}

bool Mscan::sleeping() const {
    return (regs_[kCtl1] & kSlpak) != 0;
}

uint32_t Mscan::bit_rate() const {
    if (!on_bus() || (regs_[kCtl1] & kClksrc) == 0) {
        return 0;
    }
    return mscan::bit_rate(m->bus_hz(), regs_[kBtr0], regs_[kBtr1]);
}

uint8_t Mscan::filter_mode() const {
    return (regs_[kIdac] >> 4) & 3;
}

int Mscan::selected() const {
    for (int b = 0; b < mscan::kTransmitBuffers; b++) {
        if ((regs_[kTbsel] >> b & 1) != 0) {
            return b;
        }
    }
    return -1;
}

// A frame from the bus, or the controller's own in loop-back. False if no filter takes it.
bool Mscan::take(const common::CanFrame& frame) {
    std::array<uint8_t, 8> accept{};
    std::array<uint8_t, 8> mask{};
    const auto bank = [this](uint16_t offset) { return std::span(regs_).subspan(offset, 4); };
    std::ranges::copy(bank(kIdar4), std::ranges::copy(bank(kIdar0), accept.begin()).out);
    std::ranges::copy(bank(kIdmr4), std::ranges::copy(bank(kIdmr0), mask.begin()).out);
    const auto hit = mscan::filter_hit(frame, mscan::FilterMode(filter_mode()), accept, mask);
    if (!hit) {
        return false;
    }
    regs_[kCtl0] |= kRxfrm;
    if (waiting_ == kReceiveDepth) {
        regs_[kRflg] |= kOvrif;
        missed_++;
        return true;
    }
    Received& slot = fifo_[waiting_++];
    slot = {};
    mscan::put_frame(slot.bytes, frame);
    slot.hit = *hit;
    regs_[kRflg] |= kRxf;
    received_++;
    return true;
}

bool Mscan::receive(const common::CanFrame& frame, const common::CanNode& from, uint64_t now) {
    (void)from;
    if (m == nullptr) {
        return false;
    }
    sync(now);
    // (a CAN FD frame is a form error to a classic controller)
    if (!on_bus() || frame.isFD || (regs_[kCtl1] & kLoopb) != 0) {
        return false;
    }
    if (sleeping()) {
        if ((regs_[kCtl0] & kWupe) != 0) {
            // the frame that wakes it is lost
            regs_[kCtl0] &= uint8_t(~kSlprq);
            regs_[kCtl1] &= uint8_t(~kSlpak);
            regs_[kRflg] |= kWupif;
            update_irqs(now);
        }
        missed_++;
        return false;
    }
    const bool taken = take(frame);
    update_irqs(now);
    return taken;
}

void Mscan::start_next_transmission(uint64_t now) {
    const uint8_t queued = uint8_t(~regs_[kTflg] & kAllBuffers);
    if (sending_ >= 0 || queued == 0 || !on_bus() || sleeping() || (regs_[kCtl1] & kListen) != 0) {
        return;
    }
    const uint32_t rate = bit_rate();
    if (rate == 0) {
        model_gap::warn(no_oscillator, "can: a frame to send with the oscillator as the clock, and there is no crystal: it waits");
        return;
    }
    sending_ = int8_t(mscan::next_to_send(queued, {tx_[0][mscan::kTbpr], tx_[1][mscan::kTbpr], tx_[2][mscan::kTbpr]}));
    const common::CanFrame frame = mscan::frame_in(tx_[size_t(sending_)]);
    tx_done_ = now + mscan::frame_bits(frame) * m->cfg.tick_hz / rate;
}

void Mscan::maybe_sleep() {
    if ((regs_[kCtl0] & kSlprq) != 0 && on_bus() && sending_ < 0 && (regs_[kTflg] & kAllBuffers) == kAllBuffers) {
        regs_[kCtl1] |= kSlpak;
    }
}

void Mscan::sync(uint64_t now) {
    if (now < tx_done_) {
        return;
    }
    while (now >= tx_done_) {
        const uint64_t done = tx_done_;
        const common::CanFrame frame = mscan::frame_in(tx_[size_t(sending_)]);
        regs_[kTflg] |= uint8_t(1u << sending_);
        regs_[kTarq] &= uint8_t(~(1u << sending_));
        sending_ = -1;
        tx_done_ = kNever;
        sent_++;
        if ((regs_[kCtl1] & kLoopb) != 0) {
            take(frame);
        } else if (bus_ != nullptr) {
            bus_->send(*this, frame, done);
        }
        start_next_transmission(done);
    }
    maybe_sleep();
    update_irqs(now);
}

void Mscan::update_irqs(uint64_t now) {
    const uint8_t on = regs_[kRflg] & regs_[kRier];
    wakeup_irq.set((on & kWupif) != 0, now);
    error_irq.set((on & (kCscif | kOvrif)) != 0, now);
    receive_irq.set((on & kRxf) != 0, now);
    transmit_irq.set((regs_[kTflg] & regs_[kTier] & kAllBuffers) != 0, now);
}

// What initialisation mode puts back to its reset value: the flags, their enables and the queues.
void Mscan::enter_initialisation() {
    regs_[kCtl0] = uint8_t((regs_[kCtl0] & (kWupe | kSlprq)) | kInitrq);
    regs_[kCtl1] = uint8_t((regs_[kCtl1] | kInitak) & ~kSlpak);
    for (const uint16_t offset : {kRflg, kRier, kTier, kTarq, kTaak, kTbsel}) {
        regs_[offset] = 0;
    }
    regs_[kTflg] = kAllBuffers;
    waiting_ = 0;
    sending_ = -1;
    tx_done_ = kNever;
}

void Mscan::reset() {
    regs_.fill(0);
    tx_ = {};
    fifo_ = {};
    regs_[kCtl1] = kListen;
    enabled_once_ = false;
    enter_initialisation();
    update_irqs(m->now());
}

uint8_t Mscan::read(uint16_t offset) {
    if (offset >= kTxWindow) {
        const int b = selected();
        const size_t k = offset - kTxWindow;
        return b < 0 || k >= mscan::kBufferBytes ? uint8_t{0} : tx_[size_t(b)][k];
    }
    if (offset >= kRxWindow) {
        return fifo_[0].bytes[offset - kRxWindow];
    }
    switch (offset) {
        case kCtl0: return uint8_t(regs_[kCtl0] | (on_bus() && !sleeping() ? kSynch : 0));
        case kTbsel: {
            const int b = selected();
            return b < 0 ? uint8_t{0} : uint8_t(1u << b);
        }
        case kIdac: return uint8_t((regs_[kIdac] & 0x30) | (waiting_ != 0 ? fifo_[0].hit & 7 : 0));
        default: return regs_[offset];
    }
}

void Mscan::write_control0(uint8_t value, uint64_t now) {
    uint8_t next = uint8_t((regs_[kCtl0] & kRxfrm & ~value) | (value & 0x2C));
    if ((value & kTime) != 0) {
        model_gap::warn(time_stamps, "can: time stamps are not modelled: they read as stored");
    }
    const bool initialising = (regs_[kCtl1] & kInitak) != 0;
    if ((value & kInitrq) != 0) {
        regs_[kCtl0] = uint8_t(next | (value & kSlprq) | kInitrq);
        if (!initialising) {
            enter_initialisation();
        }
        return;
    }
    // Sleep cannot be asked for while a wake-up is unacknowledged.
    if ((value & kSlprq) != 0 && (regs_[kRflg] & kWupif) == 0) {
        next |= kSlprq;
    }
    regs_[kCtl0] = next;
    regs_[kCtl1] &= uint8_t(~(kInitak | ((next & kSlprq) == 0 ? kSlpak : 0)));
    if (initialising && on_bus()) {
        SPDLOG_INFO("can: running at {} bit/s", bit_rate());
    }
    maybe_sleep();
    start_next_transmission(now);
}

void Mscan::write(uint16_t offset, uint8_t value) {
    const uint64_t now = m->now();
    const bool initialising = (regs_[kCtl1] & kInitak) != 0;
    if (offset >= kTxWindow) {
        const int b = selected();
        const size_t k = offset - kTxWindow;
        // a buffer that is queued is the controller's
        if (b >= 0 && (regs_[kTflg] >> b & 1) != 0 && k <= mscan::kTbpr) {
            tx_[size_t(b)][k] = value;
        }
        return;
    }
    if (offset >= kRxWindow) {
        return;
    }
    if (offset >= kFilters) {
        if (initialising) {
            regs_[offset] = value;
        }
        return;
    }
    switch (offset) {
        case kCtl0: write_control0(value, now); break;
        case kCtl1:
            if (initialising) {
                // CANE is written once
                const uint8_t enable = enabled_once_ ? regs_[kCtl1] & kCane : value & kCane;
                enabled_once_ = enabled_once_ || (value & kCane) != 0;
                regs_[kCtl1] = uint8_t(enable | (value & 0x7C) | (regs_[kCtl1] & (kSlpak | kInitak)));
            }
            break;
        case kBtr0:
        case kBtr1:
            if (initialising) {
                regs_[offset] = value;
            }
            break;
        case kIdac:
            if (initialising) {
                regs_[kIdac] = value & 0x30;
            }
            break;
        case kRflg:
            if (initialising) {
                break;
            }
            regs_[kRflg] = uint8_t(regs_[kRflg] & ~(value & (kWupif | kCscif | kOvrif)));
            if ((value & kRxf) != 0 && waiting_ != 0) {
                // the next message comes to the front, and says so at once
                std::ranges::rotate(fifo_, fifo_.begin() + 1);
                waiting_--;
                if (waiting_ == 0) {
                    fifo_[0] = fifo_[kReceiveDepth - 1];  // (the window keeps what was read last)
                    regs_[kRflg] &= uint8_t(~kRxf);
                }
            }
            break;
        case kRier:
        case kTier:
            if (!initialising) {
                regs_[offset] = offset == kTier ? value & kAllBuffers : value;
            }
            break;
        case kTflg:
            if (!initialising && (regs_[kCtl1] & kListen) == 0) {
                const uint8_t queue = uint8_t(value & kAllBuffers & regs_[kTflg]);
                regs_[kTflg] = uint8_t(regs_[kTflg] & ~queue);
                regs_[kTaak] = uint8_t(regs_[kTaak] & ~queue);
                regs_[kTarq] = uint8_t(regs_[kTarq] & ~queue);
                start_next_transmission(now);
            }
            break;
        case kTarq:
            if (!initialising) {
                for (int b = 0; b < mscan::kTransmitBuffers; b++) {
                    const uint8_t bit = uint8_t(1u << b);
                    if ((value & bit) == 0 || (regs_[kTflg] & bit) != 0) {
                        continue;
                    }
                    if (b == sending_) {
                        regs_[kTarq] |= bit;  // (on the wire: it ends as it would have)
                    } else {
                        regs_[kTflg] |= bit;
                        regs_[kTaak] |= bit;
                    }
                }
                maybe_sleep();
            }
            break;
        case kTbsel:
            if (!initialising) {
                regs_[kTbsel] = value & kAllBuffers;
                const int b = selected();
                regs_[kTbsel] = b < 0 ? uint8_t{0} : uint8_t(1u << b);
            }
            break;
        case kMisc: break;  // (BOHOLD: there is no bus-off to be held in)
        default: break;
    }
    update_irqs(now);
}

void Mscan::save(std::vector<uint8_t>& out) const {
    common::put_value(out, regs_);
    common::put_value(out, tx_);
    common::put_value(out, fifo_);
    common::put_value(out, waiting_);
    common::put_value(out, sending_);
    common::put_value(out, enabled_once_);
    common::put_value(out, tx_done_);
    common::put_value(out, sent_);
    common::put_value(out, received_);
    common::put_value(out, missed_);
}

void Mscan::load(const uint8_t*& in) {
    common::get_value(in, regs_);
    common::get_value(in, tx_);
    common::get_value(in, fifo_);
    common::get_value(in, waiting_);
    common::get_value(in, sending_);
    common::get_value(in, enabled_once_);
    common::get_value(in, tx_done_);
    common::get_value(in, sent_);
    common::get_value(in, received_);
    common::get_value(in, missed_);
}

}  // namespace sim::mc9s12p
