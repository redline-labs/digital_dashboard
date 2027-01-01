// Everything of the unit and its car that has a name. What can be set is what a driver, a road or a workshop changes;
// it takes effect with the car's next step, a millisecond at most.
#pragma once

#include <array>
#include <cstddef>
#include <numbers>
#include <string>
#include <string_view>

#include "common/signal.h"
#include "mk60e5/top/unit.h"

namespace sim::mk60e5 {

using Signal = common::Signal<Unit>;

namespace signal_rows {

inline constexpr double kKmhPerMps = 3.6;
inline constexpr double kDegreesPerRadian = 180 / std::numbers::pi;

// An input of the car's, a double or a bool.
template <auto Input>
constexpr Signal driver(std::string_view name, std::string_view unit, double low, double high) {
    return {.name = name,
            .unit = unit,
            .read = [](Unit& u, size_t) { return double(u.car->inputs.*Input); },
            .which = 0,
            .write = [](Unit& u, size_t, double value) -> std::string {
                auto& input = u.car->inputs.*Input;
                if constexpr (std::is_same_v<decltype(u.car->inputs.*Input), bool&> ||
                              std::is_same_v<std::remove_cvref_t<decltype(u.car->inputs.*Input)>, bool>) {
                    input = value != 0;
                } else {
                    input = value;
                }
                return "";
            },
            .low = low,
            .high = high};
}

inline constexpr auto kDriver = std::to_array<Signal>({
    driver<&CarInputs::brake_pedal>("driver.brake", "", 0, 1),              // of the master cylinder's full pressure
    driver<&CarInputs::throttle>("driver.throttle", "", 0, 1),              //
    driver<&CarInputs::steering_deg>("driver.steering", "deg", -720, 720),  // the wheel's angle, left positive
    driver<&CarInputs::cruise_kmh>("driver.cruise", "km/h", 0, 300),        // the speed to hold; 0: none
    driver<&CarInputs::reverse>("driver.reverse", "", 0, 1),
    driver<&CarInputs::dsc_button>("driver.dsc_button", "", 0, 1),  // 1 while it is pressed
    driver<&CarInputs::parking_brake>("driver.parking_brake", "", 0, 1),
    driver<&CarInputs::ignition>("supply.ignition", "", 0, 1),
    driver<&CarInputs::battery_volts>("supply.battery", "V", 0, 20),
    driver<&CarInputs::slope>("road.slope", "", -0.5, 0.5),  // rise over run, uphill positive
});

inline constexpr std::array<std::string_view, 4> kFrictionNames{"road.friction.fl", "road.friction.fr",
                                                                "road.friction.rl", "road.friction.rr"};
inline constexpr std::array<std::string_view, 4> kWheelSpeedNames{"wheel.fl.speed", "wheel.fr.speed", "wheel.rl.speed",
                                                                  "wheel.rr.speed"};
inline constexpr std::array<std::string_view, 4> kCaliperNames{"wheel.fl.pressure", "wheel.fr.pressure",
                                                               "wheel.rl.pressure", "wheel.rr.pressure"};
inline constexpr std::array<std::string_view, 4> kSlipNames{"wheel.fl.slip", "wheel.fr.slip", "wheel.rl.slip",
                                                            "wheel.rr.slip"};
inline constexpr auto kWheelRows = [] {
    std::array<Signal, 4 * 4> out{};
    for (size_t k = 0; k < 4; k++) {
        out[4 * k] = {.name = kFrictionNames[k],
                      .unit = "",
                      .read = [](Unit& u, size_t wheel) { return u.car->inputs.friction[kWheels[wheel]]; },
                      .which = k,
                      .write = [](Unit& u, size_t wheel, double value) -> std::string {
                          u.car->inputs.friction[kWheels[wheel]] = value;
                          return "";
                      },
                      .low = 0.01,
                      .high = 1.5};
        out[4 * k + 1] = {.name = kWheelSpeedNames[k],
                          .unit = "km/h",
                          .read = [](Unit& u, size_t wheel) { return u.car->vehicle().wheel_kmh(kWheels[wheel]); },
                          .which = k};
        out[4 * k + 2] = {
            .name = kCaliperNames[k],
            .unit = "bar",
            .read = [](Unit& u, size_t wheel) { return u.car->hydraulics().calipers[kWheels[wheel]].bar; },
            .which = k};
        out[4 * k + 3] = {
            .name = kSlipNames[k],
            .unit = "",
            .read = [](Unit& u, size_t wheel) { return u.car->vehicle().state().tyre[kWheels[wheel]].slip; },
            .which = k};
    }
    return out;
}();

inline constexpr auto kCar = std::to_array<Signal>({
    {"car.speed", "km/h", [](Unit& u, size_t) { return u.car->speed_kmh(); }},
    {"car.yaw_rate", "deg/s",
     [](Unit& u, size_t) { return u.car->vehicle().state().body.yaw_rate * kDegreesPerRadian; }},
    // as the sensor cluster has them: with gravity's share on a slope and of a rolled body
    {"car.accel.longitudinal", "m/s^2", [](Unit& u, size_t) { return u.car->vehicle().state().body.ax_sensor; }},
    {"car.accel.lateral", "m/s^2", [](Unit& u, size_t) { return u.car->vehicle().state().body.ay_sensor; }},
    {"engine.speed", "rpm", [](Unit& u, size_t) { return u.car->engine().rpm(); }},
    {"engine.gear", "", [](Unit& u, size_t) { return double(u.car->engine().gear() + 1); }},
    {"brake.master.pressure", "bar", [](Unit& u, size_t) { return u.car->hydraulics().master_bar; }},
});

// Whether the frames of another ECU come from the car here (Car::set_sending).
inline constexpr std::array<std::string_view, kNeighbourNames.size()> kSendNames{
    "send.dme", "send.gearbox", "send.cas", "send.steer_sensor", "send.sensor_cluster", "send.others"};
static_assert([] {
    for (size_t k = 0; k < kSendNames.size(); k++) {
        if (kSendNames[k].substr(5) != kNeighbourNames[k]) {
            return false;
        }
    }
    return true;
}());
inline constexpr auto kSending = [] {
    std::array<Signal, kNeighbourNames.size()> out{};
    for (size_t k = 0; k < out.size(); k++) {
        out[k] = {.name = kSendNames[k],
                  .unit = "",
                  .read = [](Unit& u, size_t n) { return double(u.car->sending(Neighbour(n))); },
                  .which = k,
                  .write = [](Unit& u, size_t n, double value) -> std::string {
                      u.car->set_sending(Neighbour(n), value != 0);
                      return "";
                  },
                  .low = 0,
                  .high = 1};
    }
    return out;
}();

// The solenoids' mean currents, in the order of the bank (mk60e5/board/coil.h).
inline constexpr std::array<std::string_view, SolenoidBank::kCount> kCoilNames{
    "valve.inlet.fl",  "valve.inlet.fr",  "valve.inlet.rl",  "valve.inlet.rr", "valve.outlet.fl", "valve.outlet.fr",
    "valve.outlet.rl", "valve.outlet.rr", "valve.usv.front", "valve.usv.rear", "valve.hsv.front", "valve.hsv.rear"};
inline constexpr auto kCoils = [] {
    std::array<Signal, SolenoidBank::kCount> out{};
    for (size_t k = 0; k < out.size(); k++) {
        out[k] = {.name = kCoilNames[k],
                  .unit = "A",
                  .read = [](Unit& u, size_t valve) { return u.ecu.valves->coil_amps(int(valve)); },
                  .which = k};
    }
    return out;
}();

inline constexpr auto kBoard = std::to_array<Signal>({
    {"pump.speed", "", [](Unit& u, size_t) { return u.ecu.valves->pump_speed(); }},  // of its full speed
    {"relay.closed", "", [](Unit& u, size_t) { return double(u.ecu.valves->relay_closed()); }},
    // the safety monitor lets the outputs work
    {"monitor.enabled", "", [](Unit& u, size_t) { return double(u.ecu.monitor->enabled(u.ecu.machine().now())); }},
    {"supply.on", "", [](Unit& u, size_t) { return double(u.ecu.regulator->on()); }},
    {"supply.hold", "", [](Unit& u, size_t) { return double(u.ecu.regulator->hold()); }},
});

inline constexpr std::array<std::string_view, 2> kBitRateNames{"ptcan.bit_rate", "fcan.bit_rate"};
inline constexpr std::array<std::string_view, 2> kSentNames{"ptcan.sent", "fcan.sent"};
inline constexpr std::array<std::string_view, 2> kReceivedNames{"ptcan.received", "fcan.received"};
// What the unit's controllers counted.
inline constexpr auto kCan = [] {
    std::array<Signal, 3 * 2> out{};
    for (size_t k = 0; k < 2; k++) {
        out[3 * k] = {.name = kBitRateNames[k],
                      .unit = "bit/s",
                      .read = [](Unit& u, size_t n) { return double(u.ecu.soc.can[n]->controller().bit_rate()); },
                      .which = k};
        out[3 * k + 1] = {
            .name = kSentNames[k],
            .unit = "",
            .read = [](Unit& u, size_t n) { return double(u.ecu.soc.can[n]->controller().frames_sent()); },
            .which = k};
        out[3 * k + 2] = {
            .name = kReceivedNames[k],
            .unit = "",
            .read = [](Unit& u, size_t n) { return double(u.ecu.soc.can[n]->controller().frames_received()); },
            .which = k};
    }
    return out;
}();

}  // namespace signal_rows

inline constexpr auto kSignals =
    common::joined(signal_rows::kDriver, signal_rows::kWheelRows, signal_rows::kCar, signal_rows::kSending,
                   signal_rows::kCoils, signal_rows::kBoard, signal_rows::kCan);
static_assert(common::signals_are_sound(kSignals));

}  // namespace sim::mk60e5
