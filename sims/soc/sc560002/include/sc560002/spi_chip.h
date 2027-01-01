// A chip on the queued SPI (sc560002/qspi.h), addressed by chip selects: what a board's EEPROM, ASIC or latch is to the
// master.
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

namespace sim::sc560002 {

// The fault point on a chip's reply: the word the master sees for the word the chip returned, at `now`.
using SpiTap = std::function<uint32_t(uint32_t rx, uint64_t now)>;

// One transaction is the frames sent while the chip's select stays asserted: begin(), xfer() for each, end().
class SpiSlave {
   public:
    virtual ~SpiSlave() = default;
    virtual const char* name() const = 0;
    virtual void begin() {
    }
    // A frame of `bits` bits: the word out, the reply back. The master cuts the reply to the frame.
    virtual uint32_t xfer(uint32_t word, unsigned bits) = 0;
    // When the select will rise, told before end(): the master exchanges a queue's frames at once, but on the wire they
    // take until then. Not told of a select held until the queue's end is read (Qspi::SelectRelease), nor at a reset.
    virtual void select_rises_at(uint64_t time) {
        (void)time;
    }
    virtual void end() {
    }

    // Part of the master's snapshot.
    virtual void save(std::vector<uint8_t>& out) const {
        (void)out;
    }
    virtual void load(const uint8_t*& in) {
        (void)in;
    }
};

}  // namespace sim::sc560002
