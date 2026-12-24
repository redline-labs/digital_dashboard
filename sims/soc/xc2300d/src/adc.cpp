#include "xc2300d/adc.h"

#include <algorithm>
#include <bit>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "xc2300d/registers.h"

namespace sim::xc2300d {

namespace {
constexpr uint32_t kB = kAdcBase;
constexpr uint32_t kGlobctr = kB + 0x10, kGlobstr = kB + 0x12, kAsenr = kB + 0x18, kChctr = kB + 0x20, kResr = kB + 0x40,
                   kVfr = kB + 0x80, kRssr = kB + 0x82, kEvinfr = kB + 0xA0, kEvincr = kB + 0xA2, kEvinpr0 = kB + 0xA8,
                   kEvinpr8 = kB + 0xAC, kEvinpr12 = kB + 0xAE, kRcr = kB + 0xB0, kInpcr = kB + 0xC0, kQueue0 = kB + 0xE0,
                   kCrcr1 = kB + 0xE8, kCrpr1 = kB + 0xEA, kCrmr1 = kB + 0xEC, kQueue2 = kB + 0xF0, kChctrHigh = kB + 0x220,
                   kCrcr1e = kB + 0x214, kCrpr1e = kB + 0x216;
constexpr unsigned kScanEvent = 1, kResultEvent = 8;
constexpr uint16_t kWaitForRead = 0x40, kResultInterrupt = 0x10;

model_gap::Once<4> gap;
}  // namespace

Adc::Adc() : Device("soc.adc", common::Timing::Timed) {
}

void Adc::attach(c166::Machine& machine) {
    using c166::Access;
    Device::attach(machine);
    machine.claim_storage(kB, kB + 0x0E);       // trigger inputs, KSCFG, ID
    machine.claim_storage(kGlobctr, kGlobctr);
    machine.claim(kGlobstr, kGlobstr, *this, Access::Device, Access::Device);
    machine.claim_storage(kB + 0x14, kAsenr);
    machine.claim_storage(kChctr, kChctr + 30);
    machine.claim(kResr, kResr + 0x3E, *this, Access::Device, Access::Device);
    machine.claim(kVfr, kVfr, *this, Access::Device, Access::Device);
    machine.claim(kRssr, kRssr, *this, Access::Plain, Access::Device);
    machine.claim_storage(kB + 0x84, kB + 0x8A);  // limits
    machine.claim_storage(kB + 0x90, kB + 0x9E);  // channel events
    machine.claim(kEvinfr, kEvincr, *this, Access::Plain, Access::Device);
    machine.claim_storage(kEvinpr0, kEvinpr12);
    machine.claim(kRcr, kRcr + 14, *this, Access::Device, Access::Device);
    machine.claim_storage(kInpcr, kInpcr + 2);
    machine.claim_storage(kB + 0xC8, kB + 0xDE);
    machine.claim(kQueue0, kQueue0 + 6, *this, Access::Plain, Access::Device);
    machine.claim(kCrcr1, kCrmr1, *this, Access::Device, Access::Device);
    machine.claim(kQueue2, kQueue2 + 6, *this, Access::Plain, Access::Device);
    machine.claim_storage(kB + 0x200, kB + 0x20A);
    machine.claim(kCrcr1e, kCrpr1e, *this, Access::Device, Access::Device);
    machine.claim_storage(kChctrHigh, kChctrHigh + 10);
}

void Adc::reset() {
    results_ = {};
    valid_ = 0;
    pending_ = 0;
    converting_ = -1;
    done_ = kNever;
    set_reg(kB + 0x08, 0x3300);
    set_reg(kGlobctr, 0x00FF);
    set_reg(kB + 0x84, 0x0198);
    set_reg(kB + 0x86, 0x0E64);
    set_reg(kB + 0x88, 0x0554);
    set_reg(kB + 0x8A, 0x0AA8);
    set_reg(kQueue0 + 2, 0x0020);
    set_reg(kQueue2 + 2, 0x0020);
}

uint16_t Adc::channel_control(size_t channel) const {
    return reg(channel < 16 ? uint32_t(kChctr + 2 * channel) : uint32_t(kChctrHigh + 2 * (channel - 16)));
}

// tC = (2 + STC + bits + 2) / fADCI + 2 / fSYS (data sheet: 12 + STC and 16 + STC converter clocks for 10 and 12 bits)
uint64_t Adc::conversion_cycles() const {
    const uint16_t input_class = reg(kInpcr + 2 * (channel_control(size_t(converting_)) >> 10 & 1u));
    const unsigned width = input_class >> 8 & 3u;
    const unsigned clocks = (width == 0 ? 12u : width == 1 ? 16u : 10u) + (input_class & 0xFFu);
    const unsigned divider = std::max(1u, unsigned(reg(kGlobctr) & 0x3F)) + 1;
    return uint64_t(clocks) * divider + 2;
}

void Adc::start(uint64_t now) {
    const bool on = (reg(kGlobctr) >> 8 & 3) == 3;
    const unsigned gate = reg(kCrmr1) & 3u;
    if (converting_ >= 0 || pending_ == 0 || !on || gate == 0 || (reg(kAsenr) & 2) == 0) {
        return;
    }
    if (gate != 1) {
        model_gap::warn(gap, 0, "xc2300d: ADC scan gated by a pin, converted without");
    }
    const int channel = std::bit_width(pending_) - 1;
    const unsigned target = channel_control(size_t(channel)) >> 12 & 7u;
    if ((reg(kRcr + 2 * target) & kWaitForRead) != 0 && (valid_ >> target & 1) != 0) {
        return;
    }
    pending_ &= ~(1u << channel);
    converting_ = channel;
    done_ = now + conversion_cycles();
}

void Adc::event(unsigned flag) {
    set_reg(kEvinfr, uint16_t(reg(kEvinfr) | (1u << flag)));
    uint32_t pointers = kEvinpr0;
    unsigned shift = 4 * flag;
    if (flag >= kResultEvent) {
        const unsigned result = flag - kResultEvent;
        if ((reg(kRcr + 2 * result) & kResultInterrupt) == 0) {
            return;
        }
        pointers = result < 4 ? kEvinpr8 : kEvinpr12;
        shift = 4 * (result & 3);
    } else if ((reg(kCrmr1) & 0x08) == 0) {
        return;
    } else {
        set_reg(kEvincr, uint16_t(reg(kEvincr) | (1u << flag)));
    }
    m().request(kNodeAdc + (reg(pointers) >> shift & 3u));
}

void Adc::load_scan() {
    const uint32_t channels = (uint32_t(reg(kCrcr1e) & 0x3F) << 16) | reg(kCrcr1);
    pending_ = (reg(kCrmr1) & 0x20) != 0 ? pending_ | channels : channels;
}

void Adc::sync(uint64_t now) {
    while (done_ <= now) {
        const uint64_t at = done_;
        const auto channel = size_t(converting_);
        const uint16_t input_class = reg(kInpcr + 2 * (channel_control(channel) >> 10 & 1u));
        const unsigned width = input_class >> 8 & 3u;
        const uint16_t bits = width == 0 ? uint16_t{0xFFC} : width == 1 ? uint16_t{0xFFF} : uint16_t{0xFF0};
        const unsigned target = channel_control(channel) >> 12 & 7u;
        results_[target] = uint16_t((channel & 0xF) << 12 | (inputs_[channel] & bits));
        valid_ = uint8_t(valid_ | (1u << target));
        converting_ = -1;
        done_ = kNever;
        conversions_++;
        if (pending_ == 0) {
            event(kScanEvent);
            if ((reg(kCrmr1) & 0x10) != 0) {
                load_scan();
            }
        }
        event(kResultEvent + target);
        start(at);
    }
}

uint16_t Adc::peek(uint32_t address) {
    if (address >= kResr && address < kResr + 0x40) {
        const uint16_t result = results_[(address >> 1) & 7];
        return (address & 0x10) != 0 ? uint16_t(result & 0xFFF) : result;
    }
    if (address >= kRcr && address < kRcr + 16) {
        const unsigned index = (address - kRcr) / 2;
        return uint16_t((reg(address) & 0x7B) | ((valid_ >> index & 1) << 12));
    }
    switch (address) {
        case kGlobstr:
            return uint16_t((converting_ >= 0 ? 1u | unsigned(converting_ << 3) : 0u) | (reg(kGlobctr) & 0x0300u));
        case kVfr: return valid_;
        case kCrpr1: return uint16_t(pending_);
        case kCrpr1e: return uint16_t(pending_ >> 16);
        default: return reg(address);
    }
}

uint16_t Adc::read(uint32_t address) {
    const uint16_t value = peek(address);
    // the application views (RESR, RESRA) take the result
    if (address >= kResr && address < kResr + 0x20) {
        const unsigned index = address >> 1 & 7;
        valid_ = uint8_t(valid_ & ~(1u << index));
        set_reg(kRssr, uint16_t(index << 12 | results_[index] >> 12));
        start(m().now());
    }
    return value;
}

void Adc::write(uint32_t address, uint16_t value, uint16_t mask) {
    const uint64_t now = m().now();
    if (address >= kRcr && address < kRcr + 16) {
        value = merged(address, value, mask);
        set_reg(address, value);
        if ((value & 0x2B) != 0) {
            model_gap::warn(gap, 1, "xc2300d: ADC RCR{} = {:04X}: data reduction, filter or FIFO", (address - kRcr) / 2, value);
        }
        start(now);
        return;
    }
    switch (address) {
        case kVfr:
            valid_ = uint8_t(valid_ & ~value);
            start(now);
            return;
        case kEvinfr:
            for (unsigned flag = 0; flag < 16; flag++) {
                if ((value >> flag & 1) != 0) {
                    event(flag);
                }
            }
            return;
        case kEvincr:
            set_reg(kEvinfr, uint16_t(reg(kEvinfr) & ~value));
            set_reg(kEvincr, uint16_t(reg(kEvincr) & ~value));
            return;
        case kCrcr1: case kCrcr1e:
            set_reg(address, merged(address, value, mask));
            return;
        case kCrpr1: case kCrpr1e: {
            const uint32_t control = address - 2;
            set_reg(control, merged(control, value, mask));
            if (((reg(kCrmr1) & 0x40) != 0) == (address == kCrpr1e)) {
                load_scan();
                start(now);
            }
            return;
        }
        case kCrmr1:
            value = merged(address, value, mask);
            set_reg(address, value & 0x007F);
            if ((value & 0x0100) != 0) {
                pending_ = 0;
            }
            if ((value & 0x0200) != 0) {
                load_scan();
            }
            if ((value & 0x0004) != 0) {
                model_gap::warn(gap, 2, "xc2300d: ADC scan started by a trigger input");
            }
            start(now);
            return;
        default:
            if (address >= kQueue0 && address < kQueue2 + 8) {
                if ((address & 0xF) == 6) {
                    model_gap::warn(gap, 3, "xc2300d: a channel queued on the ADC ({:04X} = {:04X})", address, value);
                }
                set_reg(address, merged(address, value, mask));
            }
            return;
    }
}

void Adc::save(std::vector<uint8_t>& out) const {
    common::put_value(out, inputs_);
    common::put_value(out, results_);
    common::put_value(out, valid_);
    common::put_value(out, pending_);
    common::put_value(out, converting_);
    common::put_value(out, done_);
}

void Adc::load(const uint8_t*& in) {
    common::get_value(in, inputs_);
    common::get_value(in, results_);
    common::get_value(in, valid_);
    common::get_value(in, pending_);
    common::get_value(in, converting_);
    common::get_value(in, done_);
}

}  // namespace sim::xc2300d
