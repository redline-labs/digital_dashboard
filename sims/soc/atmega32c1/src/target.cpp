#include "atmega32c1/target.h"

#include <algorithm>
#include <utility>

#include "atmega32c1/registers.h"

namespace sim::atmega32c1 {

static_assert(kFlashSize == avr::kFlashWords * 2, "avr::Target has the whole flash");

namespace {
constexpr bool in_eeprom(uint32_t address) {
    return address >= avr::kEepromBase && address - avr::kEepromBase < kEepromSize;
}
}  // namespace

Target::Target(Atmega32c1& soc, common::Symbols symbols) : avr::Target(soc.m, std::move(symbols)), soc_(soc) {
}

bool Target::peek_byte(uint32_t address, uint8_t& value) {
    if (!in_eeprom(address)) {
        return avr::Target::peek_byte(address, value);
    }
    value = soc_.eeprom->contents()[address - avr::kEepromBase];
    return true;
}
bool Target::poke_byte(uint32_t address, uint8_t value) {
    if (!in_eeprom(address)) {
        return avr::Target::poke_byte(address, value);
    }
    soc_.eeprom->poke(uint16_t(address - avr::kEepromBase), value);
    return true;
}

std::optional<double> Target::read_device_name(const std::string& name, std::string& error) {
    if (const auto signal = DebugTarget::read_device_name(name, error)) {
        return signal;
    }
    const auto* const r = std::ranges::find(kRegisterNames, name, &NamedRegister::name);
    if (r == std::end(kRegisterNames)) {
        return std::nullopt;
    }
    unsigned value = m_.peek(r->address);
    if (r->bytes == 2) {
        value |= unsigned{m_.peek(uint16_t(r->address + 1))} << 8;
    }
    return value;
}

}  // namespace sim::atmega32c1
