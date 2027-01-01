// What a device on this core's bus can tell the machine beyond common::MmioDevice. A device of a peripheral that other
// cores have too is a plain MmioDevice, and gets the answers below.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common/mmio.h"
#include "mcore/bad_access.h"

namespace sim::mcore {

class Machine;

// A register by the name a debugger reads it by. `count` of them, `stride` bytes apart, are NAME[0] and so on.
struct DeviceRegister {
    std::string_view name;
    uint32_t offset;
    uint8_t width;  // bytes
    uint16_t count = 1;
    uint16_t stride = 0;
};

// Offsets in a device's window, `end` exclusive.
struct OffsetRange {
    uint32_t begin;
    uint32_t end;
};

// How a device is on the bus.
struct Placement {
    uint32_t base = 0;
    uint32_t size = 0;
    // The parts that answer; the rest of the window is a transfer error. Empty: all of it.
    std::vector<OffsetRange> answered{};
    // The registers for supervisors only: a user's access has no effect and is a transfer error.
    std::vector<OffsetRange> supervisor{};
};

class Device : public common::MmioDevice {
   public:
    using common::MmioDevice::MmioDevice;

    // Whether a user's access there, in one of Placement::supervisor, is refused now. For protection that the device
    // can switch off.
    virtual bool refuses_user_access(uint32_t offset, unsigned size) const {
        (void)offset;
        (void)size;
        return true;
    }

    // The core's clock has changed, at `now`, and the device has been synced to then. One that counts the system clock
    // has to work out its next event again.
    virtual void core_clock_changed(uint64_t now) {
        (void)now;
    }

    // Whether a write there can move the next event of another device: a pin that one watches, a frame on a bus. False
    // is for registers that are storage, and saves the machine looking at all of them.
    virtual bool write_reaches_other_devices(uint32_t offset) const {
        (void)offset;
        return true;
    }

    // Until when reading there again gives what it gave just now and changes nothing: kNever, until the program writes
    // the device; 0: not known. It lets the machine skip the passes of a loop that polls the register.
    virtual uint64_t read_stable_until(uint32_t offset, unsigned size) const {
        (void)offset;
        (void)size;
        return 0;
    }

    virtual std::span<const DeviceRegister> registers() const {
        return {};
    }

   protected:
    friend class Machine;
    Machine* machine_ = nullptr;  // once it has been added
};

// A device's registers as bytes, big-endian, at any width. Past the end they read 0 and a write is dropped.
class RegisterBytes {
   public:
    explicit RegisterBytes(size_t size, uint8_t fill = 0) : bytes_(size, fill) {
    }

    size_t size() const {
        return bytes_.size();
    }
    void fill(uint8_t value) {
        bytes_.assign(bytes_.size(), value);
    }
    uint32_t get(uint32_t offset, unsigned size) const {
        check(offset, size);
        uint32_t value = 0;
        for (unsigned i = 0; i < size; i++) {
            value = (value << 8) | (offset + i < bytes_.size() ? bytes_[offset + i] : 0u);
        }
        return value;
    }
    void put(uint32_t offset, unsigned size, uint32_t value) {
        check(offset, size);
        for (unsigned i = 0; i < size && offset + i < bytes_.size(); i++) {
            bytes_[offset + i] = uint8_t(value >> (8 * (size - 1 - i)));
        }
    }
    uint16_t get16(uint32_t offset) const {
        return uint16_t(get(offset, 2));
    }
    void put16(uint32_t offset, uint16_t value) {
        put(offset, 2, value);
    }
    uint32_t get32(uint32_t offset) const {
        return get(offset, 4);
    }
    void put32(uint32_t offset, uint32_t value) {
        put(offset, 4, value);
    }
    void save(std::vector<uint8_t>& out) const {
        out.insert(out.end(), bytes_.begin(), bytes_.end());
    }
    void load(const uint8_t*& in) {
        bytes_.assign(in, in + bytes_.size());
        in += bytes_.size();
    }

   private:
    void check(uint32_t offset, unsigned size) const {
        if (offset + size > bytes_.size()) {
            bus_note::raise(BadAccessKind::PastBlock);
        }
    }
    std::vector<uint8_t> bytes_;
};

}  // namespace sim::mcore
