// The analog-to-digital converter (ADC12B10C, $0070-$009F): sequences of one to ten conversions with their times, ten
// results, the fast flag clearing, the automatic compare and the special channels. The external trigger is not modelled.
#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "common/irq_line.h"
#include "hcs12/periph.h"

namespace sim::mc9s12p {

// The code for a voltage at a resolution of 8, 10 or 12 bits. The 12-bit curve has its steps at whole codes, the others
// at half ones (reference manual, table 9-9).
uint16_t atd_code(double volts, double vrh, int bits);

class Atd final : public hcs12::Periph {
   public:
    static constexpr size_t kChannels = 10;

    explicit Atd(double vrh = 5.0) : hcs12::Periph("atd", common::Timing::Timed), vrh_(vrh) {
    }

    common::IrqLine sequence_irq;
    common::IrqLine compare_irq;

    // The voltage on ANn at the end of a sample. The board's.
    std::function<double(size_t channel)> volts;

    uint64_t conversions() const {
        return conversions_;
    }

    uint64_t next_event() const override {
        return done_;
    }
    void sync(uint64_t now) override;
    void reset() override;
    uint8_t read(uint16_t offset) override;
    uint8_t peek(uint16_t offset) override;
    void write(uint16_t offset, uint8_t value) override;
    void bus_clock_changed(uint64_t now) override;
    std::span<const hcs12::DeviceRegister> registers() const override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    int bits() const;
    uint32_t sequence_length() const;
    uint64_t conversion_ticks() const;
    void start(uint64_t now);
    void abort();
    void finish_conversion();
    uint16_t convert() const;
    void update_irqs(uint64_t now);

    double vrh_;
    std::array<uint8_t, 0x30> regs_{};
    std::array<uint16_t, kChannels> results_{};
    uint16_t complete_ = 0;  // CCF
    uint32_t index_ = 0;     // conversions done of this sequence
    uint32_t slot_ = 0;      // the conversion counter: the next result register
    uint32_t channel_ = 0;
    uint64_t done_ = kNever;
    uint64_t conversions_ = 0;
};

}  // namespace sim::mc9s12p
