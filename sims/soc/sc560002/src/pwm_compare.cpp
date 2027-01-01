#include "sc560002/pwm_compare.h"

#include "common/snapshot_io.h"
#include "mios_registers.h"

namespace sim::sc560002 {

namespace mdasm = mios::mdasm;

uint8_t PwmCompare::mode() const {
    return uint8_t(control_ & mdasm::kMode);
}

bool PwmCompare::compares() const {
    return mode() == uint8_t(Mode::OutputB) || mode() == uint8_t(Mode::OutputAb) || mode() == uint8_t(Mode::FlagOnly);
}

uint16_t PwmCompare::control() const {
    return mode() >= kFirstOutputMode && flipflop_ ? control_ | mdasm::kPin : control_;
}

void PwmCompare::write_control(uint16_t value) {
    control_ = value & (mdasm::kWiredOr | mdasm::kFreezeEnable | mdasm::kPolarity | mdasm::kBus | mdasm::kMode);
    if (mode() >= kFirstOutputMode) {
        if ((value & mdasm::kForceB) != 0) {
            flipflop_ = false;
        } else if ((value & mdasm::kForceA) != 0) {
            flipflop_ = true;
        }
    }
    armed_ = armed_ && compares();
}

void PwmCompare::arm() {
    armed_ = compares();
}

std::optional<int> PwmCompare::match() {
    armed_ = false;
    if (mode() == uint8_t(Mode::FlagOnly)) {
        return kFlagOnlyFlag;
    }
    flipflop_ = true;
    return mode() == uint8_t(Mode::OutputAb) ? std::optional(kOutputFlag) : std::nullopt;
}

bool PwmCompare::pin() const {
    const bool inverted = (control_ & mdasm::kPolarity) != 0 && (control_ & mdasm::kWiredOr) == 0;
    return mode() != uint8_t(Mode::Disabled) && flipflop_ != inverted;
}

void PwmCompare::save(std::vector<uint8_t>& out) const {
    common::put_value(out, control_);
    common::put_value(out, flipflop_);
    common::put_value(out, armed_);
}

void PwmCompare::load(const uint8_t*& in) {
    common::get_value(in, control_);
    common::get_value(in, flipflop_);
    common::get_value(in, armed_);
}

}  // namespace sim::sc560002
