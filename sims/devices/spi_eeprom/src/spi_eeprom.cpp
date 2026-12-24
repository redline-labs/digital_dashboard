#include "spi_eeprom/spi_eeprom.h"

#include <algorithm>
#include <stdexcept>

#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::devices {

namespace {
constexpr uint8_t kWrsr = 0x01, kWrite = 0x02, kRead = 0x03, kWrdi = 0x04, kRdsr = 0x05, kWren = 0x06, kWrid = 0x82, kRdid = 0x83;
constexpr uint8_t kA8 = 0x08;     // in READ and WRITE of a 4 Kbit part
constexpr uint8_t kWel = 0x02;    // status: write enable latch
constexpr uint8_t kBlock = 0x0C;  // BP1 and BP0
model_gap::Once<256> gap;
}  // namespace

SpiEeprom::SpiEeprom(SpiEepromConfig config, std::span<uint8_t> storage) : config_(config), storage_(storage) {
    if (storage.size() != 128 && storage.size() != 256 && storage.size() != 512) {
        throw std::invalid_argument("spi_eeprom: the storage is 128, 256 or 512 bytes");
    }
    if (config.page != 8 && config.page != 16 && config.page != 32) {
        throw std::invalid_argument("spi_eeprom: a page is 8, 16 or 32 bytes");
    }
    id_page_.fill(0xFF);
    std::ranges::copy(config.id, id_page_.begin());
}

void SpiEeprom::select(bool selected) {
    if (selected == selected_) {
        return;
    }
    selected_ = selected;
    if (selected) {
        opcode_ = 0;
        count_ = 0;
        address_ = 0;
        written_mask_ = 0;
    } else if (count_ != 0) {
        finish();
    }
}

bool SpiEeprom::is_protected(uint32_t address) const {
    const auto size = uint32_t(storage_.size());
    switch ((status_ & kBlock) >> 2) {
        case 1: return address >= size / 4 * 3;
        case 2: return address >= size / 2;
        case 3: return true;
        default: return false;
    }
}

uint8_t SpiEeprom::exchange(uint8_t out) {
    if (!selected_) {
        return 0xFF;
    }
    const uint32_t index = count_++;
    if (index == 0) {
        opcode_ = out;
        return 0xFF;
    }
    const uint8_t opcode = (opcode_ & ~kA8) == kRead || (opcode_ & ~kA8) == kWrite ? uint8_t(opcode_ & ~kA8) : opcode_;
    switch (opcode) {
        case kRdsr:
            return uint8_t(status_ | 0xF0);
        case kWrsr:
            if (index == 1) {
                written_[0] = out;
                written_mask_ = 1;
            }
            return 0xFF;
        case kWren: case kWrdi:
            return 0xFF;
        case kRead: case kRdid: {
            if (index == 1) {
                address_ = opcode == kRead && (opcode_ & kA8) != 0 ? out | 0x100u : out;
                return 0xFF;
            }
            const uint32_t at = address_ + index - 2;
            return opcode == kRead ? storage_[at % storage_.size()] : id_page_[at % id_page_.size()];
        }
        case kWrite: case kWrid:
            if (index == 1) {
                address_ = opcode == kWrite && (opcode_ & kA8) != 0 ? out | 0x100u : out;
            } else {
                const uint32_t place = (address_ + index - 2) % config_.page;
                written_[place] = out;
                written_mask_ |= 1u << place;
            }
            return 0xFF;
        default:
            model_gap::warn(gap, opcode_, "spi_eeprom: opcode {:02X}, not modelled", opcode_);
            return 0xFF;
    }
}

void SpiEeprom::finish() {
    const uint8_t opcode = opcode_ == (kWrite | kA8) ? kWrite : opcode_;
    if (opcode == kWren || opcode == kWrdi) {
        status_ = uint8_t(opcode == kWren ? status_ | kWel : status_ & ~kWel);
        return;
    }
    if ((opcode != kWrite && opcode != kWrsr && opcode != kWrid) || written_mask_ == 0 || (status_ & kWel) == 0) {
        return;
    }
    if (opcode == kWrsr) {
        status_ = uint8_t(written_[0] & kBlock);
        return;
    }
    status_ = uint8_t(status_ & ~kWel);
    if (opcode == kWrid) {
        for (uint32_t k = 0; k < std::min<uint32_t>(config_.page, uint32_t(id_page_.size())); k++) {
            id_page_[k] = (written_mask_ >> k & 1) != 0 ? written_[k] : id_page_[k];
        }
        return;
    }
    const uint32_t page = address_ / config_.page * config_.page % uint32_t(storage_.size());
    if (is_protected(page)) {
        return;
    }
    for (uint32_t k = 0; k < config_.page; k++) {
        if ((written_mask_ >> k & 1) != 0) {
            storage_[page + k] = written_[k];
        }
    }
    if (on_change) {
        on_change();
    }
}

void SpiEeprom::save(std::vector<uint8_t>& out) const {
    out.insert(out.end(), storage_.begin(), storage_.end());
    common::put_value(out, id_page_);
    common::put_value(out, selected_);
    common::put_value(out, opcode_);
    common::put_value(out, count_);
    common::put_value(out, address_);
    common::put_value(out, status_);
    common::put_value(out, written_);
    common::put_value(out, written_mask_);
}

void SpiEeprom::load(const uint8_t*& in) {
    std::copy_n(in, storage_.size(), storage_.begin());
    in += storage_.size();
    common::get_value(in, id_page_);
    common::get_value(in, selected_);
    common::get_value(in, opcode_);
    common::get_value(in, count_);
    common::get_value(in, address_);
    common::get_value(in, status_);
    common::get_value(in, written_);
    common::get_value(in, written_mask_);
}

}  // namespace sim::devices
