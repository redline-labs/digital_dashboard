// The brake controller: the SC560002 and the board's other chips, wired pin to pin. ecu.cpp is the schematic.
//
// The rest of the car meets it at its connectors only:
//   KL30, KL15      battery and ignition: regulator->set_inputs()
//   the hydraulic block's solenoids and its pump: valves
//   the sensors     the wheels' speeds: wheel_speed(); the pressures: asic
//   the switches    soc.ports
//   PT-CAN, F-CAN   soc.can_bus[0], soc.can_bus[1]
//   the K-line      soc.k_line()
//
// A part's path, "board.asic" or "soc.qspi", is what a scenario names its faults by.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "common/faults.h"
#include "common/part.h"
#include "mcore/machine.h"
#include "mk60e5/board/asic.h"
#include "mk60e5/board/eeprom.h"
#include "mk60e5/board/regulator.h"
#include "mk60e5/board/safety_monitor.h"
#include "mk60e5/board/valve_latch.h"
#include "mk60e5/board/valves.h"
#include "sc560002/soc.h"

namespace sim::mk60e5 {

// The select pins of the queued SPI, as the program sets them for each chip.
namespace spi_select {
inline constexpr uint8_t kSafetyMonitor = 1;
inline constexpr uint8_t kEeprom = 2;
inline constexpr uint8_t kValveLatch = 4;
inline constexpr uint8_t kAsic = 5;
}  // namespace spi_select

// The switches and supplies on the microcontroller's ports.
namespace port_pin {
inline constexpr uint8_t kBrakePedal = 0x01;     // port A: 1 while the pedal is pressed
inline constexpr uint8_t kDscButton = 0x02;      // port A: 0 while the button is pressed
inline constexpr uint8_t kIgnition = 0x10;       // ports A and C: KL15
inline constexpr uint8_t kParkingBrake = 0x02;   // port C: 0 while it is applied; not confirmed on a unit
inline constexpr uint8_t kClusterSupply = 0x01;  // port D, an output: the supply of the sensor cluster on F-CAN
inline constexpr uint8_t kRelayData = 0x20;      // port D, outputs: the relay driver's command port
inline constexpr uint8_t kRelayClock = 0x40;
}  // namespace port_pin

struct EcuConfig {
    mcore::MachineConfig machine{};
    sc560002::SocImages images{};
    // Whether the flash has a boot loader, which then runs first. Otherwise a reset starts the application with what
    // the boot loader would have left: its vector table and the clock.
    bool boot_loader = false;
    std::vector<uint8_t> eeprom{};  // the cells, from 0. Short: the rest is erased
};

// Whether an image of the flash has a boot loader: its vector table at 0.
bool has_boot_loader(const sc560002::SocImages& images);

class Ecu {
   public:
    // The vector table of an application without a boot loader.
    static constexpr uint32_t kApplication = 0x40000;

    // Powered, with the ignition on, after the power-on reset. Throws std::invalid_argument if an image does not fit.
    explicit Ecu(EcuConfig config);
    Ecu(const Ecu&) = delete;
    Ecu& operator=(const Ecu&) = delete;

    mcore::Machine& machine() {
        return soc.machine();
    }

    // The battery off and on again: every chip starts as at a power-on, and the EEPROM keeps its cells.
    void power_cycle();

    // Every part registers its fault points here, so it is the first to be built and the last to go.
    common::FaultList faults;

    sc560002::Sc560002 soc;
    common::Part<Regulator> regulator;    // board.regulator: the supply part of the ASIC
    common::Part<SafetyMonitor> monitor;  // board.monitor
    common::Part<Asic> asic;              // board.asic
    common::Part<ValveLatch> latch;       // board.latch
    common::Part<Valves> valves;          // board.valves: the relay, the solenoids and the pump
    common::Part<Eeprom> eeprom;          // board.eeprom

    // The timer channel that a wheel's sensor is wired to.
    struct WheelSpeedInput {
        sc560002::Mios* timer;
        int channel;
    };
    // Front left, front right, rear left, rear right.
    std::array<WheelSpeedInput, 4> wheel_speed_inputs() const;
    bool sensor_cluster_supplied() const {
        return (soc.ports->pins(sc560002::Port::D) & port_pin::kClusterSupply) != 0;
    }

   private:
    void connect_spi();
    void connect_can_transceivers();
    void connect_valves();
    void connect_supply();
    void connect_resets();
};

}  // namespace sim::mk60e5
