// How the chip reports errors of its memories: two modules with a register of flags each, at 0xF50000 for the flash
// and at 0xD50000 most likely for the cache and the RAM, and a mask with which software provokes an error to see them
// work. No manual of it is public; all of this was measured unless it says otherwise.
//
//   F5 +0x000  FLAGS      bit 1 a corrected error, bit 2 an uncorrectable one, bit 0 never seen set. 1 clears.
//      +0x104  ERRINJ_LO  the mask's low word
//      +0x200  five words of control (not known), stored. The first is 0x1000 after a reset.
//   D5 +0x000  FLAGS
//      +0x108  ERRINJ_HI  the mask's high word. (+0x200 is the MISR.)
//
// What else there is of the two pages is a transfer error. The flags of D5 drive the chip's error output.
//
// The mask corrupts nothing. A read of 0xE0000C gives its high word, and when the two words differ then, a store of
// the value that was read raises the flag of a corrected error in both modules. The unit carries that through moves
// and arithmetic into a store anywhere. Here it is the next store into ERRINJ_LO, where software has reason to put it.
// The unit drops that one store.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "common/faults.h"
#include "common/net.h"
#include "mcore/device.h"
#include "sc560002/map.h"
#include "sc560002/plain_page.h"

namespace sim::sc560002 {

// What the two modules share. Module F5 saves it.
struct ErrState {
    static constexpr uint32_t kCorrected = 2;
    static constexpr uint32_t kUncorrectable = 4;
    static constexpr uint32_t kFlagBits = 7;
    static constexpr size_t kModuleF5 = 0;
    static constexpr size_t kModuleD5 = 1;

    std::array<uint32_t, 2> flags{};  // by module
    uint32_t inj_lo = 0;
    uint32_t inj_hi = 0;
    uint64_t provoked = 0;  // errors that software asked for
    bool carried = false;   // the next store into ERRINJ_LO is of a value that flags

    bool error_out() const {
        return (flags[kModuleD5] & kFlagBits) != 0;
    }
    // Sets `flag` in both modules, or in one. Whether that changed any.
    bool raise(uint32_t flag);
    bool raise_in(size_t module, uint32_t flag);

    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);
};

class ErrFlags final : public PlainPage {
   public:
    static constexpr std::array<mcore::DeviceRegister, 3> kRegisters{{
        {"FLAGS", 0x000, 4},
        {"ERRINJ_LO", 0x104, 4},
        {"ERRINJ_HI", 0x108, 4},
    }};

    static mcore::Placement placement(size_t module);

    ErrFlags(size_t module, std::shared_ptr<ErrState> state);

    std::function<void()> on_change;  // after a write or a reset that changed flags
    // ErrState::error_out() as the board's net. Whoever drives it does so from on_change; a restored snapshot sets its
    // level from here.
    std::shared_ptr<common::Net<bool>> error_line;

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;
    std::span<const mcore::DeviceRegister> registers() const override {
        return kRegisters;
    }

   private:
    uint32_t& flags() {
        return state_->flags[module_];
    }
    void write_mask(uint32_t offset, uint32_t value);
    void changed() const;

    size_t module_;
    std::shared_ptr<ErrState> state_;
};

// The page at 0xE00000: ones, but for the word that reads the mask's high word.
class InjectionProbe final : public PlainPage {
   public:
    static constexpr uint32_t kProbeOffset = 0x0C;

    static mcore::Placement placement() {
        return {.base = map::kErrorInjection, .size = map::kPage};
    }

    explicit InjectionProbe(std::shared_ptr<ErrState> errors);

    uint32_t read(uint32_t offset, unsigned size) override;

   private:
    std::shared_ptr<ErrState> errors_;
};

// Cells of the flash or the RAM that read inverted, by the fault point SITE.defect.
//
// The code covers 64 bits. Any data read of a word that has a defect decodes all of it: an odd number of wrong bits is
// corrected, and an even number is not and gives the wrong data. Both modules flag it. Instructions and the literals of
// lrw, jmpi and jsri are read from elsewhere (mcore/machine.h) and have no defects.
class MemDefects final : public mcore::Device {
   public:
    struct Defect {
        uint32_t addr = 0;  // of the 64-bit word
        uint64_t flip = 0;  // the bits that read inverted, bit 63 the first byte's highest
        bool operator==(const Defect&) const = default;
    };

    explicit MemDefects(std::shared_ptr<ErrState> errors, const common::FaultSite& site = {});

    // The defects there are from now on. Those of one word add up: a bit that is flipped twice is right.
    void set(const std::vector<Defect>& defects);
    const std::vector<Defect>& defects() const {
        return defects_;
    }
    common::FaultPointBase& defect_point() {
        return defect_fault_;
    }

    std::function<void()> on_change;  // the flags have changed
    uint64_t corrected = 0;           // reads; not in a snapshot
    uint64_t uncorrectable = 0;

    // A data read of `size` bytes that gave `value`.
    void on_read(uint32_t address, unsigned size, uint32_t& value);

    uint32_t read(uint32_t, unsigned) override {
        return 0;
    }
    void write(uint32_t, unsigned, uint32_t) override {
    }
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    void hook_reads();

    std::shared_ptr<ErrState> errors_;
    std::vector<Defect> defects_;  // one for each word
    common::FaultPoint<std::vector<Defect>> defect_fault_;
};

// "flip": the bits of the 32-bit word at the argument addr that are set in Effect::bits.
bool apply_effect(std::vector<MemDefects::Defect>& defects, const common::Effect& effect, const common::FaultContext&);

}  // namespace sim::sc560002
