#include "spi_nor/spi_nor.h"

#include <algorithm>

#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::devices {

namespace {

sim::model_gap::Once<256> unknown_opcode;
sim::model_gap::Once<1> sfdp;
sim::model_gap::Once<1> protect;

// What an opcode is, as far as its phases go.
enum class Kind : uint8_t {
    Unknown,
    Read,       // address, dummy, then data out of the array
    Program,    // address, then data in
    Erase,      // address
    ChipErase,  // nothing more
    ReadReg,    // data out of a register, repeating
    WriteReg,   // data in to a register
    Simple,     // a command alone
};

struct Op {
    Kind kind = Kind::Unknown;
    unsigned address = 3;  // 4 for a 4-byte command; 3 follows the addressing mode
    unsigned dummy = 0;
    bool four = false;  // always 4-byte addresses
    uint32_t erase = 0;
};

constexpr Op op(uint8_t code) {
    switch (code) {
        case 0x03: return {Kind::Read};
        case 0x0B: return {Kind::Read, 3, 1};
        case 0x3B: return {Kind::Read, 3, 1};
        case 0x6B: return {Kind::Read, 3, 1};
        case 0xBB: return {Kind::Read, 3, 1};
        case 0xEB: return {Kind::Read, 3, 3};
        case 0x13: return {Kind::Read, 4, 0, true};
        case 0x0C: return {Kind::Read, 4, 1, true};
        case 0x3C: return {Kind::Read, 4, 1, true};
        case 0x6C: return {Kind::Read, 4, 1, true};
        case 0xBC: return {Kind::Read, 4, 1, true};
        case 0xEC: return {Kind::Read, 4, 3, true};
        case 0x02: return {Kind::Program};
        case 0x32: return {Kind::Program};
        case 0x38: return {Kind::Program};
        case 0x12: return {Kind::Program, 4, 0, true};
        case 0x34: return {Kind::Program, 4, 0, true};
        case 0x3E: return {Kind::Program, 4, 0, true};
        case 0x20: return {Kind::Erase, 3, 0, false, 0x1000};
        case 0x52: return {Kind::Erase, 3, 0, false, 0x8000};
        case 0xD8: return {Kind::Erase, 3, 0, false, 0x10000};
        case 0x21: return {Kind::Erase, 4, 0, true, 0x1000};
        case 0x5C: return {Kind::Erase, 4, 0, true, 0x8000};
        case 0xDC: return {Kind::Erase, 4, 0, true, 0x10000};
        case 0x60:
        case 0xC7:
        case 0xC4: return {Kind::ChipErase};
        case 0x05:  // status
        case 0x35:  // configuration (Spansion CR1, Winbond SR2)
        case 0x15:  // configuration (Macronix)
        case 0x2B:  // security register (Macronix)
        case 0x70:  // flag status (Micron)
        case 0x9E:
        case 0x9F:
        case 0xAF:  // identification
        case 0xC8:  // extended address (Micron, Winbond)
        case 0x16:  // bank address (Spansion)
        case 0x85:  // volatile configuration (Micron)
        case 0x65:  // enhanced volatile configuration (Micron)
        case 0xB5:  // nonvolatile configuration (Micron)
            return {Kind::ReadReg};
        case 0x01:  // status (and Spansion's configuration after it)
        case 0xC5:  // extended address
        case 0x17:  // bank address
        case 0x81:
        case 0x61:
        case 0xB1:
            return {Kind::WriteReg};
        case 0x06:  // write enable
        case 0x04:  // write disable
        case 0x50:  // clear flag status (Micron)
        case 0xB7:  // enter 4-byte
        case 0xE9:  // exit 4-byte
        case 0x66:  // reset enable
        case 0x99:  // reset
        case 0xF0:  // software reset (Spansion)
        case 0x30:  // clear status (Spansion)
        case 0xB9:  // deep power-down
        case 0xAB:  // release from it
            return {Kind::Simple};
        default:
            return {};
    }
}

constexpr uint8_t kWip = 1u << 0, kWel = 1u << 1;

}  // namespace

SpiNor::SpiNor(SpiNorConfig config, std::span<uint8_t> storage) : config_(config), storage_(storage) {
    reset();
}

void SpiNor::reset() {
    selected_ = false;
    phase_ = Phase::Command;
    opcode_ = 0;
    written_.clear();
    status_ = config_.status_reset;
    config_reg_ = 0;
    flag_status_ = 0x80;
    extended_address_ = 0;
    volatile_config_ = 0xFB;
    enhanced_config_ = 0xFF;
    nonvolatile_config_ = 0xFFFF;
    four_byte_ = false;
    reset_enabled_ = false;
    powered_down_ = false;
}

uint32_t SpiNor::address() const {
    uint32_t a = address_;
    if (address_bytes_ == 3) {
        a |= uint32_t(extended_address_) << 24;
    }
    return storage_.empty() ? 0 : static_cast<uint32_t>(a % storage_.size());
}

void SpiNor::select(bool selected) {
    if (selected == selected_) {
        return;
    }
    selected_ = selected;
    if (selected) {
        phase_ = Phase::Command;
        written_.clear();
        collected_ = 0;
        index_ = 0;
        address_ = 0;
    } else {
        finish();
    }
}

void SpiNor::begin(uint8_t opcode) {
    opcode_ = opcode;
    const Op o = op(opcode);
    collected_ = 0;
    index_ = 0;
    address_ = 0;
    if (powered_down_ && opcode != 0xAB) {
        phase_ = Phase::Ignore;  // only the release is heard in deep power-down
        return;
    }
    if (opcode != 0x99) {
        reset_enabled_ = opcode == 0x66;
    }
    switch (o.kind) {
        case Kind::Unknown:
            sim::model_gap::warn(unknown_opcode, opcode, "spi_nor: opcode 0x{:02x} is not modelled (reads 0xFF)",
                                 opcode);
            phase_ = Phase::Ignore;
            return;
        case Kind::Read:
        case Kind::Program:
        case Kind::Erase:
            address_bytes_ = o.four || four_byte_ ? 4 : 3;
            dummy_bytes_ = o.dummy;
            phase_ = Phase::Address;
            return;
        case Kind::ChipErase:
        case Kind::ReadReg:
        case Kind::WriteReg:
        case Kind::Simple:
            address_bytes_ = 0;
            dummy_bytes_ = 0;
            phase_ = Phase::Data;
            return;
    }
}

uint8_t SpiNor::register_byte(size_t index) const {
    switch (opcode_) {
        case 0x05:
            return status_;
        case 0x35:
        case 0x15:
            return config_reg_;
        case 0x2B:
            return 0;  // not locked, no program or erase failure
        case 0x70:
            return static_cast<uint8_t>(flag_status_ | (four_byte_ ? 1 : 0));
        case 0x9E:
        case 0x9F:
        case 0xAF:
            return index < config_.jedec_id.size() ? config_.jedec_id[index] : 0;
        case 0xC8:
        case 0x16:
            return static_cast<uint8_t>(extended_address_ | (opcode_ == 0x16 && four_byte_ ? 0x80 : 0));
        case 0x85:
            return volatile_config_;
        case 0x65:
            return enhanced_config_;
        case 0xB5:
            return static_cast<uint8_t>(nonvolatile_config_ >> (8 * (index & 1)));
        default:
            return 0xFF;
    }
}

uint8_t SpiNor::data(uint8_t out) {
    const Op o = op(opcode_);
    const size_t i = index_++;
    switch (o.kind) {
        case Kind::Read: {
            if (storage_.empty()) return 0xFF;
            return storage_[(address() + i) % storage_.size()];
        }
        case Kind::ReadReg:
            return register_byte(opcode_ == 0x05 || opcode_ == 0x70 || opcode_ == 0x35 || opcode_ == 0x15 || opcode_ == 0x2B ? 0 : i);
        case Kind::Program:
        case Kind::WriteReg:
            written_.push_back(out);
            return 0xFF;
        case Kind::Erase:
        case Kind::ChipErase:
        case Kind::Simple:
        case Kind::Unknown:
            return 0xFF;
    }
    return 0xFF;
}

uint8_t SpiNor::exchange(uint8_t out) {
    if (!selected_) {
        return 0xFF;
    }
    switch (phase_) {
        case Phase::Command:
            begin(out);
            return 0xFF;
        case Phase::Address:
            address_ = (address_ << 8) | out;
            if (++collected_ == address_bytes_) {
                collected_ = 0;
                phase_ = dummy_bytes_ != 0 ? Phase::Dummy : Phase::Data;
            }
            return 0xFF;
        case Phase::Dummy:
            if (++collected_ == dummy_bytes_) {
                phase_ = Phase::Data;
            }
            return 0xFF;
        case Phase::Data:
            return data(out);
        case Phase::Ignore:
            return 0xFF;
    }
    return 0xFF;
}

void SpiNor::changed(uint32_t offset, uint32_t length) {
    if (on_change) {
        on_change(offset, length);
    }
}

void SpiNor::finish() {
    const Op o = op(opcode_);
    const bool addressed = phase_ == Phase::Data || phase_ == Phase::Dummy;
    if (phase_ == Phase::Command || phase_ == Phase::Ignore) {
        return;
    }
    const bool wel = (status_ & kWel) != 0;
    switch (o.kind) {
        case Kind::Program:
            if (wel && addressed && !storage_.empty()) {
                if ((status_ & 0x3C) != 0) {
                    sim::model_gap::warn(protect, "spi_nor: block protection bits are set but not enforced");
                }
                // a page program wraps within its page; bits only clear
                const uint32_t base = address();
                const uint32_t page_start = base - base % config_.page;
                const size_t n = std::min<size_t>(written_.size(), config_.page);
                const size_t skip = written_.size() - n;  // more than a page: the last page's worth is kept
                for (size_t k = 0; k < n; ++k) {
                    const uint32_t at = page_start + (base - page_start + uint32_t(k)) % config_.page;
                    storage_[at % storage_.size()] &= written_[skip + k];
                }
                changed(page_start, config_.page);
            }
            status_ &= static_cast<uint8_t>(~kWel);
            break;
        case Kind::Erase:
            if (wel && addressed && !storage_.empty()) {
                const uint32_t start = address() - address() % o.erase;
                const auto n = static_cast<uint32_t>(std::min<size_t>(o.erase, storage_.size() - start));
                std::fill_n(storage_.begin() + start, n, uint8_t{0xFF});
                changed(start, n);
            }
            status_ &= static_cast<uint8_t>(~kWel);
            break;
        case Kind::ChipErase:
            if (wel) {
                std::fill(storage_.begin(), storage_.end(), uint8_t{0xFF});
                changed(0, static_cast<uint32_t>(storage_.size()));
            }
            status_ &= static_cast<uint8_t>(~kWel);
            break;
        case Kind::WriteReg:
            if (written_.empty()) break;
            switch (opcode_) {
                case 0x01:
                    if (wel) {
                        status_ = static_cast<uint8_t>((written_[0] & 0xFC) | (status_ & kWip));
                        if (written_.size() > 1) config_reg_ = written_[1];
                    }
                    break;
                case 0xC5:
                    extended_address_ = written_[0];
                    break;
                case 0x17:
                    extended_address_ = written_[0] & 0x7F;
                    four_byte_ = (written_[0] & 0x80) != 0;
                    break;
                case 0x81:
                    volatile_config_ = written_[0];
                    break;
                case 0x61:
                    enhanced_config_ = written_[0];
                    break;
                case 0xB1:
                    nonvolatile_config_ = static_cast<uint16_t>(written_[0] | (written_.size() > 1 ? written_[1] << 8 : 0xFF00));
                    break;
                default:
                    break;
            }
            status_ &= static_cast<uint8_t>(~kWel);
            break;
        case Kind::Simple:
            switch (opcode_) {
                case 0x06:
                    status_ |= kWel;
                    break;
                case 0x04:
                    status_ &= static_cast<uint8_t>(~kWel);
                    break;
                case 0xB7:
                    four_byte_ = true;
                    break;
                case 0xE9:
                    four_byte_ = false;
                    break;
                case 0x99:
                    if (reset_enabled_) reset();
                    break;
                case 0xF0:
                    reset();
                    break;
                case 0x30:
                case 0x50:
                    flag_status_ = 0x80;
                    break;
                case 0xB9:
                    powered_down_ = true;
                    break;
                case 0xAB:
                    powered_down_ = false;
                    break;
                default:
                    break;
            }
            break;
        case Kind::Read:
        case Kind::ReadReg:
        case Kind::Unknown:
            break;
    }
    written_.clear();
    phase_ = Phase::Command;
}

void SpiNor::save(std::vector<uint8_t>& out) const {
    for (uint8_t v : {status_, config_reg_, flag_status_, extended_address_, volatile_config_, enhanced_config_}) {
        common::put_value(out, v);
    }
    common::put_value(out, nonvolatile_config_);
    common::put_value(out, four_byte_);
    common::put_value(out, reset_enabled_);
    common::put_value(out, powered_down_);
    // a snapshot falls between commands: a part mid-command is deselected by the restore
}

void SpiNor::load(const uint8_t*& in) {
    for (uint8_t* v : {&status_, &config_reg_, &flag_status_, &extended_address_, &volatile_config_,
                       &enhanced_config_}) {
        common::get_value(in, *v);
    }
    common::get_value(in, nonvolatile_config_);
    common::get_value(in, four_byte_);
    common::get_value(in, reset_enabled_);
    common::get_value(in, powered_down_);
    selected_ = false;
    phase_ = Phase::Command;
    written_.clear();
}

}  // namespace sim::devices
