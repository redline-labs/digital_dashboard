// MDASM46, the MIOS's 16-bit compare with an output: its status and control register, its output flip-flop and its pin.
// Each write of the compare register arms it for one match (measured, November 2026). What a match does depends on the
// mode. The trailing edge of the output modes, which the B register gives, is not modelled.
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace sim::sc560002 {

class PwmCompare {
   public:
    enum class Mode : uint8_t {
        Disabled = 0,
        OutputB = 4,   // OCB: a match sets the flip-flop; the flag would come with B's
        OutputAb = 5,  // OCAB: sets the flip-flop and flag 46
        FlagOnly = 7,  // reserved in the MPC565: sets flag 47
    };
    static constexpr uint8_t kFirstOutputMode = 4;
    static constexpr int kOutputFlag = 46;
    static constexpr int kFlagOnlyFlag = 47;

    bool armed() const {
        return armed_;
    }
    // Whether the mode is one that compares: of the others only Disabled is meant to be still.
    bool compares() const;
    uint16_t control() const;
    void write_control(uint16_t value);
    // The compare register has been written.
    void arm();
    // The counter has reached it. The flag that this sets, if one.
    std::optional<int> match();
    // Low while the mode is Disabled, when the unit does not drive it.
    bool pin() const;
    void reset() {
        *this = {};
    }

    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);

   private:
    uint8_t mode() const;

    uint16_t control_ = 0;
    bool flipflop_ = false;
    bool armed_ = false;
};

}  // namespace sim::sc560002
