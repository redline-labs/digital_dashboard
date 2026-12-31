#include "mc9s12p/stub.h"

#include "common/model_gap.h"

namespace sim::mc9s12p {

namespace {
model_gap::Once<0x100> stored;  // by address: every stub is below $0100
}

void Stub::write(uint16_t offset, uint8_t value) {
    if (offset >= regs_.size()) {
        return;
    }
    if (value != reset_[offset]) {
        const size_t address = size_t{base_} + offset;
        model_gap::warn(stored, address & 0xFF, "{}: ${:02x} written to ${:04x}: the module is not modelled, only stored", name(), value, address);
    }
    regs_[offset] = value;
}

}  // namespace sim::mc9s12p
