// The unit in its car: what a run is made of.
#pragma once

#include <memory>
#include <utility>

#include "mk60e5/board/ecu.h"
#include "mk60e5/top/car.h"

namespace sim::mk60e5 {

struct Unit {
    explicit Unit(EcuConfig config, const CarConfig& car_config = {})
        : ecu(std::move(config)), car(std::make_shared<Car>(ecu, car_config)) {
        ecu.machine().add(car);
    }

    Ecu ecu;
    std::shared_ptr<Car> car;
};

}  // namespace sim::mk60e5
