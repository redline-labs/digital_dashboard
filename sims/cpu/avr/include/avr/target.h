// An AVR as the shared debugger sees it (common/debug/target.h). It has several memories; they are one address space here
// (memory_map.h), and pc is in bytes. The EEPROM is the part's (soc/*/target.h).
#pragma once

#include <string>
#include <vector>

#include "avr/machine.h"
#include "avr/memory_map.h"
#include "common/debug/core_target.h"

namespace sim::avr {

inline constexpr common::CoreInfo kCoreInfo{.cpu = "avr",
                                            .address_digits = 6,
                                            .little_endian = true,
                                            .pc_unit = 2,
                                            .pc_mask = kPcMask,
                                            .data_base = kDataBase,
                                            .data_size = 0x1'0000};

// SHA-256 of the whole flash, hex: which firmware this is.
std::string firmware_hash(const Core& core);

class Target : public common::CoreTarget<Machine, kCoreInfo> {
   public:
    uint64_t pc() const override;
    uint64_t stack_pointer() const override;
    std::vector<uint64_t> return_addresses() override;
    std::string firmware() const override {
        return firmware_;
    }
    // (one into the flash, for LPM, looks the same: C's pointers are taken to be into the data space)
    uint64_t data_address(uint64_t near) const override {
        return kDataBase + (near & 0xFFFF);
    }
    uint64_t pointed_to(uint64_t pointer, size_t) const override {
        return data_address(pointer);
    }

   protected:
    Target(Machine& machine, common::Symbols symbols);

    bool peek_byte(uint32_t address, uint8_t& value) override;
    bool poke_byte(uint32_t address, uint8_t value) override;
    common::Decoded decode_at(uint32_t address) override;
    common::Stop step(uint64_t max_ticks, bool& executed) override;

   private:
    bool in_data(uint32_t address) const;
    Insn insn(uint32_t word) const;
    bool after_call(uint32_t ret) const;

    const std::string firmware_;
};

}  // namespace sim::avr
