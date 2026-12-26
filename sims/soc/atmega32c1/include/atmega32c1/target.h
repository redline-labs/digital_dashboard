// The ATmega32C1 as the shared debugger sees it: the AVR's memories and registers (avr/target.h), the EEPROM at
// avr::kEepromBase, and the MCU's registers by name: PORTB, TCNT1, CANGSTA ...
#pragma once

#include <optional>
#include <string>

#include "atmega32c1/soc.h"
#include "avr/target.h"

namespace sim::atmega32c1 {

class Target : public avr::Target {
   public:
    std::optional<double> read_device_name(const std::string& name, std::string& error) override;

   protected:
    Target(Atmega32c1& soc, common::Symbols symbols);

    bool peek_byte(uint32_t address, uint8_t& value) override;
    bool poke_byte(uint32_t address, uint8_t value) override;

   private:
    Atmega32c1& soc_;
};

}  // namespace sim::atmega32c1
