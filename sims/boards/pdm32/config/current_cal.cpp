#include "pdm32/config/current_cal.h"

#include <stdexcept>

#include "pdm32/config/current_cal_dumped.h"

namespace sim::pdm32::config {

const CurrentCal& builtin_current_cal(const std::string& name) {
    static constexpr CurrentCal kUnity = pdm_config::unity_current_cal();
    if (name == "dumped") {
        return kCurrentCalDumped;
    }
    if (name == "unity") {
        return kUnity;
    }
    throw std::runtime_error("current calibration '" + name + "': unknown (dumped, unity)");
}

}  // namespace sim::pdm32::config
