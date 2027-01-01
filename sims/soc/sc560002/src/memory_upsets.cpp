#include "sc560002/memory_upsets.h"

#include "mcore/machine.h"

namespace sim::sc560002 {

MemoryUpsets::MemoryUpsets(const common::FaultSite& site)
    : Device("upsets"),
      upset_(site, "ram",
             "memory cells change under the CPU: bits flipped (xor), overwritten (set), held at a value (hold) or a "
             "block filled (fill), at a time or when an instruction is about to run",
             "xor, set, hold, fill", common::FaultPhase::Upsets,
             [this](const common::Effect& effect, double) { poke(effect); }) {
    upset_.name_effects(kRamUpsetEffects);
}

void MemoryUpsets::poke(const common::Effect& effect) {
    if (machine_ == nullptr) {
        return;
    }
    mcore::MemoryMap& memory = machine_->mem;
    const auto pointer = uint32_t(effect.arg("ptr", 0));
    const auto address = uint32_t(effect.arg("addr", 0)) + (pointer != 0 ? memory.read(pointer, 4) : 0);
    const auto size = int(effect.arg("size", 4));
    const auto upset = effect.named_effect<RamUpset>();

    if (upset == RamUpset::Fill) {
        for (int i = 0; i < size; i++) {
            memory.write(address + uint32_t(i), 1, effect.bits & 0xFF);
        }
        return;
    }
    if (size != 1 && size != 2 && size != 4) {
        return;
    }
    const uint32_t before = upset == RamUpset::Xor ? memory.read(address, unsigned(size)) : 0;
    memory.write(address, unsigned(size), before ^ effect.bits);
}

}  // namespace sim::sc560002
