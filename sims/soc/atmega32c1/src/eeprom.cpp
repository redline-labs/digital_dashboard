#include "atmega32c1/eeprom.h"

#include <algorithm>
#include <stdexcept>

#include "atmega32c1/registers.h"
#include "common/snapshot_io.h"

namespace sim::atmega32c1 {

namespace {
constexpr uint8_t kEere = 0x01, kEewe = 0x02, kEemwe = 0x04, kEerie = 0x08, kEepm = 0x30;
constexpr uint8_t kEraseOnly = 0x10, kWriteOnly = 0x20;
constexpr uint64_t kWindow = 4;  // cycles
constexpr uint16_t kAddressMask = kEepromSize - 1;
}  // namespace

Eeprom::Eeprom() : Device("eeprom", common::Timing::Timed) {
    cells_.fill(0xFF);
}

void Eeprom::load_image(std::span<const uint8_t> image) {
    if (image.size() > cells_.size()) {
        throw std::invalid_argument("atmega32c1: the EEPROM image is larger than 1 KB");
    }
    cells_.fill(0xFF);
    std::ranges::copy(image, cells_.begin());
}

void Eeprom::attach(avr::Machine& machine) {
    Device::attach(machine);
    machine.claim(reg::EECR, *this, avr::Access::Plain, avr::Access::Device);
    machine.claim_storage(reg::EEDR);
    machine.claim_storage(reg::EEARL);
    machine.claim_storage(reg::EEARH);
    machine.claim_vector(vector::kEepromReady, *this);
}

uint64_t Eeprom::next_event() const {
    return std::min(window_ends_, done_);
}

void Eeprom::sync(uint64_t now) {
    uint8_t& control = reg(reg::EECR);
    if (now >= window_ends_) {
        window_ends_ = kNever;
        control = uint8_t(control & ~kEemwe);
    }
    if (now >= done_) {
        done_ = kNever;
        control = uint8_t(control & ~kEewe);
        update_line();
    }
}

void Eeprom::update_line() {
    const uint8_t control = reg(reg::EECR);
    m().set_line(vector::kEepromReady, (control & kEerie) != 0 && (control & kEewe) == 0);
}

void Eeprom::reset() {
    window_ends_ = kNever;
    if (done_ != kNever) {
        reg(reg::EECR) = kEewe;  // a write goes on through a reset
    }
    update_line();
}

void Eeprom::write(uint16_t, uint8_t value) {
    const uint64_t now = m().now();
    uint8_t& control = reg(reg::EECR);
    const bool busy = (control & kEewe) != 0;
    const bool armed = (control & kEemwe) != 0;
    const uint16_t address = uint16_t(reg16(reg::EEARL) & kAddressMask);

    // the mode bits hold still during a write
    uint8_t next = uint8_t((value & kEerie) | (busy ? control & kEepm : value & kEepm) | (control & (kEewe | kEemwe)));
    if ((value & kEewe) && armed && !busy) {
        const uint8_t data = reg(reg::EEDR);
        uint8_t& cell = cells_[address];
        // 1.8 ms to erase or to write, 3.4 for both (the data sheet's typical times)
        uint64_t microseconds = 1800;
        switch (next & kEepm) {
            case kEraseOnly: cell = 0xFF; break;
            case kWriteOnly: cell &= data; break;
            default:
                cell = data;
                microseconds = 3400;
                break;
        }
        writes_++;
        done_ = now + microseconds * m().cfg.clock_hz / 1'000'000;
        next = uint8_t((next | kEewe) & ~kEemwe);
        window_ends_ = kNever;
    } else if ((value & kEemwe) && !(value & kEewe)) {
        next |= kEemwe;
        window_ends_ = now + kWindow;
    }
    if ((value & kEere) && !busy) {
        reg(reg::EEDR) = cells_[address];
    }
    control = next;
    update_line();
}

void Eeprom::save(std::vector<uint8_t>& out) const {
    common::put_value(out, cells_);
    for (const uint64_t v : {window_ends_, done_, writes_}) {
        common::put_value(out, v);
    }
}

void Eeprom::load(const uint8_t*& in) {
    common::get_value(in, cells_);
    common::get_value(in, window_ends_);
    common::get_value(in, done_);
    common::get_value(in, writes_);
}

}  // namespace sim::atmega32c1
