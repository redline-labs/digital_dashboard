// What the channels of the ASIC read on a healthy board at rest (asic.h, set_asic_power_up_registers).

#include <array>
#include <cstdint>

#include "mk60e5/board/asic.h"

namespace sim::mk60e5 {

namespace {

struct Level {
    uint32_t address;
    uint16_t counts;
};

// The pressure sensors are ratiometric: 0 bar is a tenth of the full scale, and nine tenths on the second, inverted
// output, which also plays the sensors' test (PressureTest). The master cylinder's, then the wheels' in order.
constexpr uint16_t kZeroBar = 0x066;
constexpr uint16_t kZeroBarInverted = 0x398;
constexpr uint16_t kHealthyWheelSensor = 0x008;  // the direction is valid

constexpr std::array kLevels = {
    Level{asic_reg::kSupplyStatus, 0},  // no warning; on_ignition() adds the ignition
    Level{asic_reg::kStageStatus, 0},   // (answered by the model)
    Level{0x290, 0},                    // two bits for each wheel sensor's fault: none
    Level{Asic::kWssStatusReg[0], kHealthyWheelSensor},
    Level{Asic::kWssStatusReg[1], kHealthyWheelSensor},
    Level{Asic::kWssStatusReg[2], kHealthyWheelSensor},
    Level{Asic::kWssStatusReg[3], kHealthyWheelSensor},
    Level{0x2C0, 0x0F8},  // the sample word of the wheel sensors: all are connected
    Level{0x078, kZeroBar},
    Level{0x088, kZeroBar},
    Level{0x0C0, kZeroBar},
    Level{0x058, kZeroBar},
    Level{0x068, kZeroBar},
    Level{0x0E0, kZeroBarInverted},
    Level{0x080, kZeroBarInverted},
    Level{0x070, kZeroBarInverted},
    Level{0x0D0, kZeroBarInverted},
    Level{0x0B8, kZeroBarInverted},
    Level{0x0F0, 0x200},                // the ADC's reference, at half of the scale
    Level{asic_reg::kBatteryAdc, 755},  // 13.5 V; on_battery() sets it
    Level{0x0B0, 877},                  // an internal supply, as a unit reads it
    Level{0x0C8, 107},
};
static_assert([] {
    for (const Level& level : kLevels) {
        if (level.address % 8 != 0 || asic_reg::index(level.address) >= asic_reg::kCount ||
            level.counts > asic_reg::kDataMask) {
            return false;
        }
    }
    return true;
}());

}  // namespace

void set_asic_power_up_registers(Asic& asic) {
    for (const Level& level : kLevels) {
        asic.set_fixed_register(asic_reg::index(level.address), level.counts);
    }
    for (int wheel = 0; wheel < int(Asic::kWssStatusReg.size()); wheel++) {
        asic.wheel_rotation(wheel, 1.0);  // before any rotation they read forward
    }
    asic.set_secondary({asic_reg::index(0x0E0), asic_reg::index(0x080), asic_reg::index(0x070), asic_reg::index(0x0D0),
                        asic_reg::index(0x0B8)});
    // What this channel measures is not known. On a unit it takes a handful of levels, from sample to sample: these are
    // its first sixteen, every 10 ms.
    asic.set_level_sequence(asic_reg::index(0x0C8),
                            {813, 127, 22, 107, 216, 35, 23, 107, 42, 103, 108, 107, 89, 108, 107, 790});
}

}  // namespace sim::mk60e5
