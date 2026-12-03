// A window of the programmable logic that is register storage: a write is kept, a read returns the last write, and a
// few registers read a value the board states (an identification register, a status that reads ready). The PL's
// function is not modelled; this is what lets firmware program it and read back what it wrote.
//
// Storage is sparse, so a window may span the PL's whole 1 GB AXI port. The first access to a window is logged as a
// model gap, once.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/mmio.h"

namespace sim::bd992 {

class PlWindow final : public common::MmioDevice {
   public:
    struct Fixed {
        uint32_t offset;  // a 32-bit register's offset in the window
        uint32_t value;
    };

    PlWindow(std::string name, std::vector<Fixed> fixed);

    uint32_t read(uint32_t offset, unsigned size) override;
    uint32_t peek(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    uint32_t word(uint32_t at) const;
    void touched();

    std::unordered_map<uint32_t, uint32_t> fixed_;
    std::unordered_map<uint32_t, uint32_t> regs_;
    bool logged_ = false;
};

}  // namespace sim::bd992
