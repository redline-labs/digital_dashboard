// RAM cells that change under the core, as a particle or a failing cell would change them: the fault point SITE.ram.
// It is no access of the core's, so nothing protects against it and it makes no error.
//
// The cells are named by the arguments addr and size (1, 2 or 4 bytes, 4 if not given; any number for fill). With ptr
// they are addr bytes past the address that the word at ptr holds, for something that a pointer leads to.
//   xor   flips the bits that are set in the value, Effect::bits
//   set   writes the value
//   hold  the same, and is for a window: again at every tick of it
//   fill  writes the value's low byte all over the block
#pragma once

#include <array>
#include <cstdint>

#include "common/faults.h"
#include "mcore/device.h"

namespace sim::sc560002 {

enum class RamUpset : uint8_t { Xor, Set, Hold, Fill };
inline constexpr std::array kRamUpsetEffects = {
    common::named("xor", RamUpset::Xor), common::named("set", RamUpset::Set), common::named("hold", RamUpset::Hold),
    common::named("fill", RamUpset::Fill)};

class MemoryUpsets final : public mcore::Device {
   public:
    explicit MemoryUpsets(const common::FaultSite& site = {});

    // For a fault that waits for an instruction (Activation::Kind::Trigger), whoever arms it calls trigger().
    common::FaultAction& point() {
        return upset_;
    }

    uint32_t read(uint32_t, unsigned) override {
        return 0;
    }
    void write(uint32_t, unsigned, uint32_t) override {
    }

   private:
    void poke(const common::Effect& effect);

    common::FaultAction upset_;
};

}  // namespace sim::sc560002
