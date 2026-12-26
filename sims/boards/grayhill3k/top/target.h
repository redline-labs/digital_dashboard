// The keypad as the shared debugger sees it (host/debug/target.h). An AVR has several memories; they are one address
// space here, as the GNU tools have it in an ELF file, so that a firmware's own symbols work as they are:
//
//   0x000000  flash, in bytes (so pc is in bytes)     0x800000  data space: r0-r31, I/O, SRAM     0x810000  EEPROM
//
// The names are the board's signals (board/signals.h) and the MCU's registers, PORTB, TCNT1, CANGSTA ...
#pragma once

#include "grayhill3k/board/keypad.h"
#include "host/debug/target.h"

namespace sim::grayhill3k {

inline constexpr uint64_t kDataBase = 0x800000;
inline constexpr uint64_t kEepromBase = 0x810000;

class KeypadTarget final : public common::DebugTarget {
   public:
    KeypadTarget(Keypad& keypad, common::Symbols symbols);

    std::string cpu() const override {
        return "avr";
    }
    int address_digits() const override {
        return 6;
    }
    bool little_endian() const override {
        return true;
    }
    double seconds() const override;
    uint64_t now() const override;
    uint64_t ticks(double seconds) const override;

    uint64_t pc() const override;
    uint64_t stack_pointer() const override;
    nlohmann::json registers() const override;
    std::optional<uint64_t> read_register(const std::string& name) const override;
    bool write_register(const std::string& name, uint64_t value) override;

    bool peek(uint64_t address, uint8_t* out, size_t size) override;
    bool poke(uint64_t address, const uint8_t* in, size_t size) override;
    common::Decoded decode(uint64_t address) override;

    void watch_pc(uint64_t pc, bool on) override;
    void skip_pc_once(uint64_t pc) override;
    int add_data_watch(uint64_t begin, uint64_t end, bool on_read, bool on_write, DataWatchFn fn) override;
    void remove_data_watch(int id) override;
    common::TargetStop run_until(uint64_t tick) override;
    common::TargetStop step_instruction(uint64_t max_ticks) override;
    bool stepped() const override {
        return stepped_;
    }
    void clear_exit() override;
    void reset() override;

    std::vector<uint64_t> return_addresses() override;

    std::any snapshot() override;
    void restore(const std::any& snapshot) override;

    const common::Symbols& symbols() const override {
        return symbols_;
    }
    std::optional<double> read_device_name(const std::string& name, std::string& error) override;

   private:
    avr::Insn insn(uint32_t word) const;
    bool after_call(uint32_t ret) const;

    Keypad& k_;
    common::Symbols symbols_;
    bool stepped_ = false;
};

}  // namespace sim::grayhill3k
