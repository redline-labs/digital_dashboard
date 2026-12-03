// A serial NOR flash: the command set the Macronix, Micron, Spansion and Winbond parts of 128 Mbit and up share, which is what
// firmware written for "a QSPI flash" uses.
//
// Reads (normal, fast, dual and quad output, dual and quad I/O; 3- and 4-byte), page program, 4 KB / 32 KB / 64 KB
// and chip erase, the status, flag-status and configuration registers, write enable, 4-byte mode, and the extended
// address (bank) register that reaches past 16 MB with 3-byte addresses. Program and erase finish at the deselect,
// at once: WIP never reads set. The JEDEC ID is the part's identity and comes from the board.
//
// Dummy bytes are what the controller sends for them: one for the fast and dual/quad-output reads (eight clocks on
// one line), the mode byte plus two for quad I/O (the controller holds the lines four wide, so ten clocks are
// counted in its byte times). An opcode the model does not know is logged once and answers 0xFF.
//
// The storage is a span the owner keeps; on_change says which bytes a program or an erase changed, for an owner that
// shows them elsewhere too (a SoC's memory-mapped window onto the flash).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "common/spi_bus.h"

namespace sim::devices {

struct SpiNorConfig {
    std::array<uint8_t, 3> jedec_id{};
    uint32_t page = 256;
    uint8_t status_reset = 0;  // status register 1 at power-up (block protect bits)
};

class SpiNor final : public common::SpiTarget {
   public:
    SpiNor(SpiNorConfig config, std::span<uint8_t> storage);

    void select(bool selected) override;
    uint8_t exchange(uint8_t out) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

    std::function<void(uint32_t offset, uint32_t length)> on_change;

    // Power-on: volatile state back to its defaults; the storage is kept.
    void reset();

    bool four_byte() const {
        return four_byte_;
    }
    uint8_t status() const {
        return status_;
    }

   private:
    enum class Phase : uint8_t { Command, Address, Dummy, Data, Ignore };

    void begin(uint8_t opcode);
    uint8_t data(uint8_t out);
    void finish();
    void changed(uint32_t offset, uint32_t length);
    uint32_t address() const;
    uint8_t register_byte(size_t index) const;

    SpiNorConfig config_;
    std::span<uint8_t> storage_;

    bool selected_ = false;
    Phase phase_ = Phase::Command;
    uint8_t opcode_ = 0;
    unsigned address_bytes_ = 0, dummy_bytes_ = 0;
    uint32_t address_ = 0;
    unsigned collected_ = 0;   // address or dummy bytes so far
    size_t index_ = 0;         // data bytes so far
    std::vector<uint8_t> written_;  // a program's or a register write's bytes, applied at the deselect

    uint8_t status_ = 0, config_reg_ = 0, flag_status_ = 0x80, extended_address_ = 0, volatile_config_ = 0xFB,
            enhanced_config_ = 0xFF;
    uint16_t nonvolatile_config_ = 0xFFFF;
    bool four_byte_ = false, reset_enabled_ = false, powered_down_ = false;
};

}  // namespace sim::devices
