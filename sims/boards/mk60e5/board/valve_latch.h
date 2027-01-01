// The valve latch, on SPI select 4 with frames of 16 bits: a frame is the new pattern of the twelve valve drivers
// (kValveWiring), its reply the read-back of their outputs under the pattern before.
//
//   11..0   0 while the output conducts, 1 while it does not; all 0 while the valve rail is down, which the outputs
//           follow
//   12      always set
//   13      clear once an output was latched with the rail up (in the reply to the next frame) or a frame was taken
//           with the rail up (in the replies after it). Set again when the rail goes down or the supply is lost
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "common/faults.h"
#include "common/net.h"
#include "mk60e5/board/valves.h"
#include "sc560002/spi_chip.h"

namespace sim::mk60e5 {

class ValveLatch : public sc560002::SpiSlave {
   public:
    // `site`: where the fault point registers (.readback).
    explicit ValveLatch(const common::FaultSite& site = {});
    common::FaultPointBase& readback_point() {
        return readback_fault_;
    }

    const char* name() const override {
        return "valves";
    }
    uint32_t xfer(uint32_t word, unsigned bits) override;

    common::Net<uint16_t> pattern;
    uint16_t last() const {
        return pattern.level();
    }
    // The outputs. None connected: the rail is up, and every output that is latched conducts.
    std::function<Valves::OutputFeedback()> feedback;

    // The supply was lost. The pattern is the board's to clear.
    void power_reset() {
        active_ = false;
    }

    // Faults of the read-back; the outputs are not affected.
    uint16_t rb_stuck_mask = 0;
    uint16_t rb_stuck_val = 0;
    uint16_t rb_flip = 0;

    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    bool active_ = false;  // bit 13 is clear
    common::FaultPoint<common::BitForce> readback_fault_;
};

}  // namespace sim::mk60e5
