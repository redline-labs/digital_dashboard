#include "i2c_regs/i2c_regs.h"

#include "common/snapshot_io.h"

namespace sim::devices {

I2cRegisters::I2cRegisters(std::string name, uint8_t reset, std::vector<std::pair<uint8_t, uint8_t>> fixed)
    : name_(std::move(name)) {
    regs_.fill(reset);
    for (const auto& [index, value] : fixed) {
        regs_[index] = value;
        fixed_[index] = true;
    }
}

bool I2cRegisters::start(bool read) {
    addressed_ = read;  // a read continues from the pointer; a write sets it first
    return true;
}

bool I2cRegisters::write(uint8_t byte) {
    if (!addressed_) {
        pointer_ = byte;
        addressed_ = true;
        return true;
    }
    if (!fixed_[pointer_]) {
        regs_[pointer_] = byte;
    }
    ++pointer_;
    return true;
}

uint8_t I2cRegisters::read(bool) {
    return regs_[pointer_++];
}

void I2cRegisters::stop() {
    addressed_ = false;
}

void I2cRegisters::save(std::vector<uint8_t>& out) const {
    out.insert(out.end(), regs_.begin(), regs_.end());
    common::put_value(out, pointer_);
}

void I2cRegisters::load(const uint8_t*& in) {
    for (size_t i = 0; i < regs_.size(); ++i) {
        if (!fixed_[i]) regs_[i] = in[i];
    }
    in += regs_.size();
    common::get_value(in, pointer_);
    addressed_ = false;
}

}  // namespace sim::devices
