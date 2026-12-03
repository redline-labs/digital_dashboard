// The Zynq's SD/SDIO controller (UG585 v1.7 chapter 13, registers in appendix B.21): an SD Host Controller (SDHCI
// 2.0) with no card in its slot. What the driver programs is kept, and what it waits for happens at once: a software
// reset completes (clearing the registers it resets), the internal clock is stable as soon as it is enabled, and a
// command ends in a command timeout, as one does with no card to answer it. PRESENT_STATE says no card is inserted,
// and the interrupt status bits are write-one-to-clear behind their enables. Data transfers, DMA and ADMA are not
// modelled -- with no card there are none.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "common/irq_line.h"
#include "common/mmio.h"

namespace sim::zynq7000 {

class Sdhci final : public common::MmioDevice {
   public:
    explicit Sdhci(std::string name);

    common::IrqLine irq;

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

    uint64_t commands() const {
        return commands_;
    }

   private:
    uint32_t read_word(uint32_t offset) const;
    void store(uint32_t offset, uint32_t value, uint32_t mask);
    void software_reset(uint32_t which);
    void update();

    std::array<uint32_t, 0x100 / 4> regs_{};
    uint64_t commands_ = 0;
    bool level_ = false;
};

}  // namespace sim::zynq7000
