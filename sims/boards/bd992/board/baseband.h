// The 4 KB page of the first baseband that holds its epoch interrupt. Once the receiver runs, the firmware's
// operating-system tick comes from this interrupt rather than from a CPU timer, so without it every thread that
// sleeps stays asleep. The page is register storage like the rest of the PL, except for the epoch's registers:
//
//   +kEpoch (16 bits)      bit 9 is set every millisecond and holds the interrupt line (PL interrupt 0) high; bit 10
//                          is the baseband's other interrupt, never raised here. The other bits are storage.
//   +kEpoch + 2 (16 bits)  writing bit 9 (10) acknowledges it. Reading a bit says an epoch came before the last was
//                          acknowledged, which the firmware treats as fatal; here one never is (a late acknowledgement
//                          is logged once instead), so it reads 0.
//
// The correlators themselves are not modelled: an epoch reports no channel with data.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "common/irq_line.h"
#include "common/mmio.h"

namespace sim::bd992 {

class BasebandEpochPage final : public common::MmioDevice {
   public:
    static constexpr uint32_t kPage = 0xD000;   // the page's offset from the baseband's base
    static constexpr uint32_t kEpoch = 0x980;   // the epoch register's offset in the page
    static constexpr uint32_t kEpochHz = 1000;
    static constexpr uint16_t kEpochBit = 1u << 9, kOtherBit = 1u << 10;

    explicit BasebandEpochPage(std::string name);

    common::IrqLine irq;

    uint32_t read(uint32_t offset, unsigned size) override;
    uint32_t peek(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

    uint64_t epochs() const {
        return epochs_;
    }
    uint64_t late() const {
        return late_;
    }

   private:
    uint32_t word(uint32_t at) const;
    uint64_t epoch_at(uint64_t n) const;
    void update();

    std::array<uint32_t, 0x1000 / 4> regs_{};
    uint16_t pending_ = 0;
    uint64_t epochs_ = 0;  // epochs so far; the next is epochs_ + 1, at epoch_at(epochs_ + 1)
    uint64_t late_ = 0;
    bool level_ = false;
};

}  // namespace sim::bd992
