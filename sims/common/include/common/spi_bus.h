// A part on a simulated SPI bus, at the level of the byte: a chip select, then a byte each way per eight clocks.
//
// Lane width (dual, quad) and dummy clocks are the controller's business: a controller hands the part what the
// firmware put in its FIFO, one byte per byte, whatever the lines it would have travelled on. A part sees a command
// begin when it is selected and end when it is deselected; a command a part does not finish by then is abandoned,
// and a write or an erase begins at the deselect, as in a real flash.
#pragma once

#include <cstdint>
#include <vector>

namespace sim::common {

class SpiTarget {
   public:
    virtual void select(bool selected) = 0;
    // The byte the controller shifted out; returns the one shifted in.
    virtual uint8_t exchange(uint8_t out) = 0;
    // A part's own state (not its storage) rides in the controller's snapshot.
    virtual void save(std::vector<uint8_t>& out) const = 0;
    virtual void load(const uint8_t*& in) = 0;

   protected:
    ~SpiTarget() = default;
};

}  // namespace sim::common
