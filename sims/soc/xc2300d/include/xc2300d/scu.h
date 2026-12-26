// The system control unit, as far as firmware waits on it: the clock generation's status answers the control registers at
// once (oscillator stable, PLL locked), the security level's password handshake, the software reset, the chip's identity.
//
// The CPU clock is not derived from the PLL registers: the machine runs at the one rate given to it, so the few milliseconds
// before the PLL is up take less time than they do on the chip. Register protection is not enforced, and the watchdog
// does not count: leaving it enabled is a model gap.
#pragma once

#include "c166/machine.h"

namespace sim::xc2300d {

class Scu final : public c166::Device {
   public:
    Scu();

    void attach(c166::Machine& machine) override;
    void reset() override;
    uint16_t read(uint32_t address) override;
    uint16_t peek(uint32_t address) override;
    void write(uint32_t address, uint16_t value, uint16_t mask) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

    uint64_t software_resets() const {
        return software_resets_;
    }

   private:
    uint16_t pll_status() const;
    void write_security(uint16_t value);

    struct State {
        bool findis = true;       // the oscillator is disconnected from the VCO
        bool regulator = true;
        uint8_t command = 0;      // words of a security command seen so far
        bool watchdog = true;
        bool by_software = false;  // the reset being taken was asked for through SWRSTCON
        uint8_t unused = 0;        // (common/snapshot_io.h)
        std::array<uint16_t, 6> clock{};  // what the clock registers held then
    } s_;
    uint64_t software_resets_ = 0;
};

}  // namespace sim::xc2300d
