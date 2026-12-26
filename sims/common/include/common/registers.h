// Register storage for a device's window, and the stub built on it.
//
// RegisterFile is a byte array read and written at any size in the bus's byte order: a byte or half-word access to
// a register sees the bytes it would on that bus, which is the one thing about a register that does depend on the
// SoC (common/mmio.h). StubModule is a module the simulator does not model: its registers are storage, some read a
// fixed value (a PLL's lock bit), and the first write of each is logged as a model gap, so firmware that starts
// depending on one shows up in the run's warnings.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "common/mmio.h"
#include "common/model_gap.h"
#include "common/soc_map.h"

namespace sim::common {

template <std::endian Order>
class RegisterFile {
   public:
    explicit RegisterFile(size_t size) : bytes_(size, 0) {
    }

    size_t size() const {
        return bytes_.size();
    }
    bool contains(uint32_t offset, unsigned size) const {
        return offset + size <= bytes_.size();
    }
    uint32_t get(uint32_t offset, unsigned size = 4) const {
        uint32_t v = 0;
        for (unsigned i = 0; i < size; ++i) {
            const uint32_t b = offset + i < bytes_.size() ? bytes_[offset + i] : 0;
            if constexpr (Order == std::endian::big) {
                v = (v << 8) | b;
            } else {
                v |= b << (8 * i);
            }
        }
        return v;
    }
    void set(uint32_t offset, unsigned size, uint32_t value) {
        for (unsigned i = 0; i < size; ++i) {
            if (offset + i < bytes_.size()) {
                const unsigned shift = Order == std::endian::big ? 8 * (size - 1 - i) : 8 * i;
                bytes_[offset + i] = static_cast<uint8_t>(value >> shift);
            }
        }
    }
    void set32(uint32_t offset, uint32_t value) {
        set(offset, 4, value);
    }
    uint32_t get32(uint32_t offset) const {
        return get(offset, 4);
    }
    // Part of a 32-bit register's value, as an access of `size` at `offset` (any alignment within it) sees it.
    static uint32_t slice(uint32_t word, uint32_t offset, unsigned size) {
        return value_of(bytes_of(word), offset & 3, size);
    }
    // A 32-bit register's value after an access of `size` at `offset` within it wrote `value`.
    static uint32_t merge(uint32_t word, uint32_t offset, unsigned size, uint32_t value) {
        std::array<uint8_t, 4> bytes = bytes_of(word);
        for (unsigned i = 0; i < size && (offset & 3) + i < 4; ++i) {
            bytes[(offset & 3) + i] = static_cast<uint8_t>(value >> shift_of(i, size));
        }
        return value_of(bytes, 0, 4);
    }
    void clear() {
        std::fill(bytes_.begin(), bytes_.end(), uint8_t{0});
    }
    void save(std::vector<uint8_t>& out) const {
        out.insert(out.end(), bytes_.begin(), bytes_.end());
    }
    void load(const uint8_t*& in) {
        std::copy(in, in + bytes_.size(), bytes_.begin());
        in += bytes_.size();
    }

   private:
    // where byte i of a value of `size` bytes lies in it
    static constexpr unsigned shift_of(unsigned i, unsigned size) {
        return Order == std::endian::big ? 8 * (size - 1 - i) : 8 * i;
    }
    static constexpr std::array<uint8_t, 4> bytes_of(uint32_t word) {
        std::array<uint8_t, 4> bytes{};
        for (unsigned i = 0; i < 4; ++i) {
            bytes[i] = static_cast<uint8_t>(word >> shift_of(i, 4));
        }
        return bytes;
    }
    // (a byte past the register's end reads as zero)
    static constexpr uint32_t value_of(const std::array<uint8_t, 4>& bytes, uint32_t at, unsigned size) {
        uint32_t v = 0;
        for (unsigned i = 0; i < size && at + i < 4; ++i) {
            v |= uint32_t(bytes[at + i]) << shift_of(i, size);
        }
        return v;
    }
    std::vector<uint8_t> bytes_;
};

// One flag per (module, register) would need a key space per module; the site is keyed by the register's word offset
// and the module's name modulo the table, and the message names the module, so a new register still shows.
inline sim::model_gap::Once<4096> stub_first_write;

template <std::endian Order>
class StubModule final : public MmioDevice {
   public:
    explicit StubModule(const StubWindow& row)
        : MmioDevice(std::string(row.name)),
          log_writes(row.log_writes),
          self_clearing(row.self_clearing.begin(), row.self_clearing.end()),
          regs_(row.size),
          written_(row.size / 4, false),
          fixed_(row.fixed.begin(), row.fixed.end()) {
    }

    uint32_t read(uint32_t offset, unsigned size) override {
        for (const RegisterValue& f : fixed_) {
            if ((offset & ~3u) == f.offset) {
                return RegisterFile<Order>::slice(f.value, offset, size);
            }
        }
        return regs_.get(offset, size);
    }
    void write(uint32_t offset, unsigned size, uint32_t value) override {
        const size_t word = offset / 4;
        if (log_writes && word < written_.size() && !written_[word]) {
            written_[word] = true;
            sim::model_gap::warn(stub_first_write, (std::hash<std::string>{}(name()) + word) % 4096,
                                 "{}: register 0x{:04x} written (0x{:x}), stored only", name(), offset & ~3u, value);
        }
        regs_.set(offset, size, value);
        for (const RegisterValue& a : self_clearing) {
            if ((offset & ~3u) == a.offset) {
                regs_.set32(a.offset, regs_.get32(a.offset) & ~a.value);
            }
        }
    }
    void reset() override {
        regs_.clear();
    }
    void save(std::vector<uint8_t>& out) const override {
        regs_.save(out);
    }
    void load(const uint8_t*& in) override {
        regs_.load(in);
    }

    // False for a module whose registers configure only what is not modelled (a DDR controller's timing), where a
    // write is expected and a warning per register would bury the ones that matter.
    const bool log_writes;
    // Command bits that clear themselves once the action is done (a reset, a flush): here it is done at once, so a
    // driver that polls for the bit to clear goes on. `value` is the mask.
    const std::vector<RegisterValue> self_clearing;

   private:
    RegisterFile<Order> regs_;
    std::vector<bool> written_;
    std::vector<RegisterValue> fixed_;
};

}  // namespace sim::common
