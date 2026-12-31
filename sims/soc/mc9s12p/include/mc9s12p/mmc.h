// The memory map control and the interrupt module: what the CPU sees through the page window at $8000 (PPAGE), where the
// vectors are (IVBR), and the part's identification. The flash itself is the flash controller's; this copies the page
// into the machine's memory when it is turned.
#pragma once

#include <cstdint>

#include "mc9s12p/flash.h"

namespace sim::mc9s12p {

inline constexpr uint16_t kPageWindow = 0x8000;
inline constexpr uint32_t kPageSize = 0x4000;
inline constexpr uint16_t kFixedPage = 0xC000;  // page $F, always there
inline constexpr uint16_t kDFlashLocal = 0x0400;

class Mmc final : public hcs12::Periph {
   public:
    // device offsets of the three windows
    static constexpr uint16_t kMode = 0x00;       // $000A
    static constexpr uint16_t kDirect = 0x11;     // $0010-$0017
    static constexpr uint16_t kPpage = 0x15;
    static constexpr uint16_t kPartId = 0x1A;     // $001A
    static constexpr uint16_t kIvbr = 0x20;       // $0120

    explicit Mmc(FlashController& flash) : hcs12::Periph("mmc"), flash_(flash) {
    }

    uint8_t page() const {
        return page_;
    }
    void set_page(uint8_t page);
    uint16_t vector_base() const {
        return uint16_t(ivbr_ << 8);
    }
    // The flash changed: show what of it the CPU sees.
    void refresh(uint32_t global, uint32_t size);

    void reset() override;
    uint8_t read(uint16_t offset) override;
    void write(uint16_t offset, uint8_t value) override;
    std::span<const hcs12::DeviceRegister> registers() const override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    void show_page();

    FlashController& flash_;
    uint8_t page_ = 0x0E;
    uint8_t direct_ = 0;
    uint8_t ivbr_ = 0xFF;
    bool direct_written_ = false;
};

}  // namespace sim::mc9s12p
