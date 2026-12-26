// An AVR as the shared debugger sees it (common/debug/target.h). It has several memories; they are one address space here,
// as the GNU tools have it in an ELF file, so that a firmware's own symbols work as they are:
//
//   0x000000  flash, in bytes (so pc is in bytes)     0x800000  data space: r0-r31, I/O, SRAM
//
// and at 0x810000 the EEPROM, which is the part's (soc/*/target.h).
#pragma once

#include <vector>

#include "avr/machine.h"
#include "common/debug/core_target.h"

namespace sim::avr {

inline constexpr uint32_t kDataBase = 0x80'0000;
inline constexpr uint32_t kEepromBase = 0x81'0000;

inline constexpr common::CoreInfo kCoreInfo{.cpu = "avr",
                                            .address_digits = 6,
                                            .little_endian = true,
                                            .pc_unit = 2,
                                            .pc_mask = kPcMask,
                                            .data_base = kDataBase,
                                            .data_size = 0x1'0000};

class Target : public common::CoreTarget<Machine, kCoreInfo> {
   public:
    uint64_t pc() const override;
    uint64_t stack_pointer() const override;
    std::vector<uint64_t> return_addresses() override;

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
};

}  // namespace sim::avr
