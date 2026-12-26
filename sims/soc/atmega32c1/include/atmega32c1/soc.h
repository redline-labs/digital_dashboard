// The ATmega32C1 as a whole: an AVR core with 32 KB of flash and 2 KB of SRAM, and the on-die peripherals at their
// addresses. A board wires its pins and its CAN bus to the world.
//
//   0x0000-0x001F  r0-r31                0x0020-0x005F  I/O (IN, OUT; SBI and CBI up to 0x3F)
//   0x0060-0x00FF  extended I/O          0x0100-0x08FF  SRAM
//
// Modelled: the ports, timers 0 and 1, CAN, the EEPROM, the watchdog, the vectors' place, idle sleep. The rest (ADC, PSC,
// SPI, LIN/UART, DAC, comparators, pin-change and external interrupts, clock prescaler, self-programming) is storage, and
// the first use of a register of it is logged as a model gap.
#pragma once

#include "atmega32c1/can.h"
#include "atmega32c1/eeprom.h"
#include "atmega32c1/map.h"
#include "atmega32c1/ports.h"
#include "atmega32c1/system.h"
#include "atmega32c1/timer.h"
#include "avr/machine.h"
#include "common/part.h"

namespace sim::atmega32c1 {

inline constexpr size_t kFlashSize = 32 * 1024;
inline constexpr uint32_t kSramSize = 2 * 1024;

struct Config {
    Fuses fuses;
    uint64_t clock_hz = 8'000'000;  // the crystal, or the internal oscillator; CLKPR is not modelled
    avr::Engine engine = avr::kDefaultEngine;
};

class Atmega32c1 {
   public:
    explicit Atmega32c1(const Config& config);
    Atmega32c1(const Atmega32c1&) = delete;
    Atmega32c1& operator=(const Atmega32c1&) = delete;

    avr::Machine m;

    common::Part<System> system;
    common::Part<Ports> ports;
    common::Part<Timer> timer0;
    common::Part<Timer> timer1;
    common::Part<Can> can;
    common::Part<Eeprom> eeprom;

   private:
    avr::Device& device(Module module) const;
};

}  // namespace sim::atmega32c1
