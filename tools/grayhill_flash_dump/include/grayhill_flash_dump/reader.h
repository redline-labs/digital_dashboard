// Reading a Grayhill 3K CAN keypad's flash and EEPROM through its running application, over SDO.
//
// The application has a service object, 0x5FFF: write a command to sub 1 and its argument to sub 2. Three commands
// arm a read -- the address written to sub 2 becomes a pointer, and every upload of sub 2 after that returns the
// four bytes there and advances it by four. The same object also enters the bootloader, resets the unit, writes
// the serial number and board variant, and ERASES THE EEPROM. So the commands are an enum of the two this tool
// needs: the others cannot be spelled here, not merely refused, and nothing is sent to 0x5FFF until 0x1018 has
// said the device is a Grayhill keypad.
//
// The pointer lives in the unit and moves on every read it serves, including one whose reply was lost. A retry
// therefore re-arms at the address it wants rather than asking again, or the image would silently skip four bytes.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <vector>

#include "canopen/bus.h"
#include "canopen/sdo.h"

namespace grayhill_flash_dump {

class DumpError : public std::runtime_error {
   public:
    using std::runtime_error::runtime_error;
};

enum class Memory : uint8_t { Eeprom, Flash };

inline constexpr uint32_t kFlashSize = 0x8000;   // ATmega32C1, bootloader included
inline constexpr uint32_t kEepromSize = 0x400;

inline constexpr uint32_t kGrayhillVendorId = 0x00000307;
inline constexpr uint32_t kKeypadProductCode = 0x0000334B;

inline constexpr uint16_t kServiceObject = 0x5FFF;
inline constexpr uint8_t kServiceCommandSub = 1;
inline constexpr uint8_t kServiceDataSub = 2;

// The value written to 0x5FFF:01 to arm a read of `memory`.
uint32_t read_command(Memory memory);
uint32_t memory_size(Memory memory);
const char* memory_name(Memory memory);

struct Identity {
    uint32_t vendor = 0;
    uint32_t product = 0;
    uint32_t revision = 0;
    uint32_t serial = 0;
};

class Reader {
   public:
    // `bus` is the one `sdo` runs on; a retry drains it of a late reply before re-arming.
    Reader(canopen::Bus& bus, canopen::SdoClient& sdo, unsigned retries = 3);

    // Reads 0x1018 and throws unless it is a Grayhill keypad. Must succeed before read().
    Identity identify();

    // `length` bytes from `from`, both multiples of four and inside the memory. `progress` is called with the bytes
    // read so far.
    std::vector<uint8_t> read(Memory memory, uint32_t from, uint32_t length,
                              const std::function<void(uint32_t)>& progress = {});

    unsigned retried() const { return retried_; }

   private:
    void arm(Memory memory, uint32_t address);

    canopen::Bus& bus_;
    canopen::SdoClient& sdo_;
    unsigned retries_;
    unsigned retried_ = 0;
    bool identified_ = false;
};

// Integrity checks on a whole dump, for the manifest.
// The application image sums, as little-endian 16-bit words, to zero (its last word is the correction); the
// bootloader starts the application only when it does.
bool application_checksum_ok(const std::vector<uint8_t>& flash);
// The EEPROM byte the application sets to stay in the bootloader after a reset.
bool bootloader_requested(const std::vector<uint8_t>& eeprom);

}  // namespace grayhill_flash_dump
