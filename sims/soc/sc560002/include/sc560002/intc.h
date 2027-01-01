// The interrupt controller: the MMC2107's INTC with 60 sources.
//
// A source requests while its bit in IFRH and IFRL is forced or its device's line is high. PLSR gives it one of 32
// levels, and NIER and FIER enable the requests of a level as normal or as fast ones. The highest level wins, and a
// fast request wins over a normal one. Its vector is 32 + level, or 64 + level for a fast one with ICR.FVE; with ICR.AE
// it is 10 for a normal and 11 for a fast one, whatever the level.
//
// A store shows in the registers at once, but at the core some cycles later (Machine::controller_delay): a request that
// is forced right before the store that masks it is taken after that store. A read of the controller waits for the
// stores before it. What does not wait is a request that is taken back and a device's line (measured, December 2026).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "mcore/device.h"
#include "mcore/interrupts.h"

namespace sim::sc560002 {

// The interrupt control register.
class Icr {
   public:
    static constexpr uint16_t kAutovectored = 0x8000;         // AE
    static constexpr uint16_t kSeparateFastVectors = 0x4000;  // FVE
    static constexpr uint16_t kMaskEnable = 0x2000;           // ME
    static constexpr uint16_t kMaskFast = 0x1000;             // MFI
    static constexpr uint16_t kMask = 0x001F;
    static constexpr uint16_t kImplemented = kAutovectored | kSeparateFastVectors | kMaskEnable | kMaskFast | kMask;

    constexpr Icr() = default;
    explicit constexpr Icr(uint16_t bits) : bits_(bits & kImplemented) {
    }

    constexpr uint16_t bits() const {
        return bits_;
    }
    constexpr bool autovectored() const {
        return (bits_ & kAutovectored) != 0;
    }
    constexpr bool separate_fast_vectors() const {
        return (bits_ & kSeparateFastVectors) != 0;
    }
    // The levels 0 to mask_level() are masked: of the normal requests, or with mask_fast() of the fast ones, and then
    // every normal one is.
    constexpr bool mask_enable() const {
        return (bits_ & kMaskEnable) != 0;
    }
    constexpr bool mask_fast() const {
        return (bits_ & kMaskFast) != 0;
    }
    constexpr unsigned mask_level() const {
        return bits_ & kMask;
    }
    constexpr bool operator==(const Icr&) const = default;

   private:
    uint16_t bits_ = kAutovectored;
};

class Intc final : public mcore::Device, public mcore::InterruptController {
   public:
    static constexpr int kSources = 60;
    static constexpr uint32_t kPriorityLevels = 0x40;  // PLSR: a byte for each source
    static constexpr std::array<mcore::DeviceRegister, 10> kRegisters{{
        {"ICR", 0x00, 2},
        {"ISR", 0x02, 2},
        {"IFRH", 0x04, 4},
        {"IFRL", 0x08, 4},
        {"IPR", 0x0C, 4},
        {"NIER", 0x10, 4},
        {"NIPND", 0x14, 4},
        {"FIER", 0x18, 4},
        {"FIPND", 0x1C, 4},
        {"PLSR", kPriorityLevels, 1, kSources, 1},
    }};

    explicit Intc(std::string name = "intc") : mcore::Device(std::move(name), common::Timing::Timed) {
    }
    // Only supervisors reach the levels.
    static mcore::Placement placement(uint32_t base);

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    std::span<const mcore::DeviceRegister> registers() const override {
        return kRegisters;
    }

    // A device's line.
    void set_line(int source, bool on) override;
    bool line(int source) const {
        return ((lines_ >> source) & 1) != 0;
    }

    // ---- as the core sees it
    Request request() const override;
    int masked_level() const override;
    uint32_t store_behind_line() const override;
    void line_fetched(uint64_t ticks) override;

    // ---- as the registers have it
    uint32_t level_of(int source) const {
        return registers_.levels[size_t(source)];
    }
    uint16_t icr() const {
        return registers_.icr.bits();
    }

    // The next store to arrive that changes the request.
    uint64_t next_event() const override;
    void sync(uint64_t now) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    // What the registers that can be written hold.
    struct Settings {
        Icr icr;
        uint64_t forced = 0;         // IFRH, IFRL
        uint32_t normal_enable = 0;  // NIER
        uint32_t fast_enable = 0;    // FIER
        std::array<uint8_t, kSources> levels{};

        bool operator==(const Settings&) const = default;
        void save(std::vector<uint8_t>& out) const;
        void load(const uint8_t*& in);
    };
    // The settings after a store that is on its way to the core.
    struct Store {
        uint64_t at = 0;
        Settings settings;
        uint32_t behind_line = kNoLine;  // the line of the cache whose fetch it waits for
    };

    uint32_t pending_levels(const Settings& settings) const;
    Request request_of(const Settings& settings) const;
    const Settings& core_settings() const;
    void arrive(size_t count);
    void arrive_until(uint64_t now);
    void tell_core_if_changed(const Request& before);

    uint32_t read_register(uint32_t reg) const;
    void write_register(uint32_t reg, uint32_t value);

    Settings registers_;
    Settings seen_;  // by the core, before the stores on their way
    // Of more stores within the delay the oldest arrives early.
    static constexpr size_t kMaxStores = 8;
    std::array<Store, kMaxStores> stores_;
    size_t store_count_ = 0;
    uint64_t lines_ = 0;  // a bit for each source
};

}  // namespace sim::sc560002
