// The flash's test words, 0x2800 to 0x37FF: the chip's maker left words there that read as an uncorrectable error, for
// software to see that the flash's error logic works (measured on a unit, November and December 2026).
//
// Uncached, a read raises the flag of module F5 and MCR.EER. With the data cached, a read that fills its line raises
// both, and module D5's flag too, and one that hits raises nothing. The flag is the line's: every word of the 32 bytes
// gives it. One read is taken as another here. The unit raises EER only when the flash's array is read and not when its
// line buffer has the line, and a fill from a line that the flash had fetched ahead raises F5's flag alone.
//
// The words are cells like any other. After an erase of their block the window reads what has been programmed there,
// by the flash's code, and a line raises flags if one of its doublewords is uncorrectable.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "mcore/device.h"
#include "sc560002/error_logic.h"
#include "sc560002/map.h"

namespace sim::sc560002 {

// What a unit holds, by line of 32 bytes and doubleword. Line n = 32q + k is ones if n + q is even, and zeros
// otherwise, but its doubleword n % 4 has two bits the other way: bit h of the first word and bit 31 - h of the second.
// Each data bit is the other way in four lines of one kind, once in each of their doublewords.
namespace test_words {

inline constexpr uint32_t kLineBytes = 32;
inline constexpr uint32_t kDoublewordsPerLine = kLineBytes / 8;
inline constexpr uint32_t kLines = map::kTestWordsSize / kLineBytes;

constexpr uint64_t base_of(uint32_t line) {
    return (line + line / 32) % 2 == 0 ? ~uint64_t{0} : 0;
}
constexpr uint64_t flipped_bits(uint32_t line) {
    const uint32_t q = line / 32;
    const uint32_t k = line % 32;
    const uint32_t h = 4 * (k / 4) + (k + q) % 4;
    return uint64_t{1} << (32 + h) | uint64_t{1} << (31 - h);
}
constexpr uint64_t factory(uint32_t line, uint32_t doubleword) {
    return doubleword == line % kDoublewordsPerLine ? base_of(line) ^ flipped_bits(line) : base_of(line);
}
static_assert(factory(0, 0) == 0xFFFF'FFFE'7FFF'FFFF && factory(1, 1) == 0x0000'0002'4000'0000);
static_assert(factory(2, 0) == ~uint64_t{0});

}  // namespace test_words

class FlashTestWords final : public mcore::Device {
   public:
    enum class Read : uint8_t { Uncached, Fill, Hit };

    static mcore::Placement placement() {
        return {.base = map::kTestWords, .size = map::kTestWordsSize};
    }

    explicit FlashTestWords(std::shared_ptr<ErrState> errors);

    // After a read that raised flags: for the chip's error output and MCR.EER.
    std::function<void()> on_error;

    bool present() const {
        return present_;
    }
    // Their block has been erased.
    void erased() {
        present_ = false;
    }
    // For a flash as a run has left it.
    void set_present(bool present) {
        present_ = present;
    }

    // Reads the doubleword at an address of the flash by its code, once the words are gone, and says whether it is
    // uncorrectable. Without it the window reads the flash's bytes.
    void set_decoder(std::function<bool(uint32_t address, uint64_t& value)> uncorrectable) {
        uncorrectable_ = std::move(uncorrectable);
    }
    // Where a store goes: to the flash controller, as one anywhere else in the flash. Without it, nowhere.
    void set_store(std::function<void(uint32_t address, unsigned size, uint32_t value)> store) {
        store_ = std::move(store);
    }

    // How many reads there were that met an error, by what the cache did.
    uint64_t reads(Read kind) const {
        return counts_[size_t(kind)];
    }

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    bool write_reaches_other_devices(uint32_t) const override {
        return false;
    }
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    using Line = std::array<uint64_t, test_words::kDoublewordsPerLine>;

    Line decoded_line(uint32_t offset, bool& flagged) const;
    uint32_t flash_bytes(uint32_t offset, unsigned size) const;
    void raise(uint32_t offset);

    std::shared_ptr<ErrState> errors_;
    std::function<bool(uint32_t, uint64_t&)> uncorrectable_;
    std::function<void(uint32_t, unsigned, uint32_t)> store_;
    bool present_ = true;
    std::array<uint64_t, 3> counts_{};  // by Read
};

}  // namespace sim::sc560002
