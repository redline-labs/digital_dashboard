#include "sc560002/misr.h"

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "mcore/machine.h"
#include "sc560002/lanes.h"

namespace sim::sc560002 {

namespace {

constexpr uint32_t kSignature = 4;
constexpr uint32_t kRegistersEnd = 8;
constexpr uint32_t kRun = 1;

sim::model_gap::Once<1> unknown_control;
sim::model_gap::Once<1> written_past;

}  // namespace

uint32_t Misr::read(uint32_t offset, unsigned size) {
    uint32_t value = 0;
    if (offset < kSignature) {
        value = on ? kRun : 0;
    } else if (offset < kRegistersEnd) {
        value = sig;
    }
    return lane_read(value, 4, offset & 3, size);
}

void Misr::write(uint32_t offset, unsigned, uint32_t value) {
    if (offset < kSignature) {
        // (at any width, as the written value's bit 0: what a narrow write does has not been measured)
        on = (value & kRun) != 0;
        listen();
        if ((value & ~kRun) != 0) {
            sim::model_gap::warn(unknown_control, "misr: CTL written 0x{:x}; only bit 0 is known", value);
        }
    } else if (offset < kRegistersEnd) {
        sig = 0;
    } else {
        sim::model_gap::warn(written_past, "misr: write to +0x{:02x}, past the two registers, dropped", offset);
    }
}

void Misr::listen() {
    if (machine_ == nullptr) {
        return;
    }
    if (!on) {
        machine_->set_snoop(nullptr);
        return;
    }
    machine_->set_snoop(
        [this](uint32_t address, unsigned size, uint32_t word) {
            if (size == 4 && address < kEnd) {
                sig = step(sig, word);
            }
        },
        kEnd);
}

void Misr::reset() {
    sig = 0;
    on = false;
    listen();
}

void Misr::save(std::vector<uint8_t>& out) const {
    common::put_value(out, sig);
    common::put_value(out, on);
}

void Misr::load(const uint8_t*& in) {
    common::get_value(in, sig);
    common::get_value(in, on);
    listen();
}

}  // namespace sim::sc560002
