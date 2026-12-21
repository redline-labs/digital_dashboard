#include "grayhill_flash_dump/reader.h"

#include <spdlog/fmt/fmt.h>

namespace grayhill_flash_dump {

namespace {

// The service object's commands carry this key in their top half.
constexpr uint32_t kServiceKey = 0x5AA50000;

constexpr uint32_t kApplicationEnd = 0x6800;  // the application image, checksum word included
constexpr uint32_t kBootFlagAddress = 0x3FF;

}  // namespace

uint32_t read_command(Memory memory) {
    switch (memory) {
        case Memory::Eeprom:
            return kServiceKey | 5;
        case Memory::Flash:
            return kServiceKey | 6;
    }
    throw DumpError("no such memory");
}

uint32_t memory_size(Memory memory) {
    switch (memory) {
        case Memory::Eeprom:
            return kEepromSize;
        case Memory::Flash:
            return kFlashSize;
    }
    throw DumpError("no such memory");
}

const char* memory_name(Memory memory) {
    switch (memory) {
        case Memory::Eeprom:
            return "eeprom";
        case Memory::Flash:
            return "flash";
    }
    return "?";
}

Reader::Reader(canopen::Bus& bus, canopen::SdoClient& sdo, unsigned retries)
    : bus_(bus), sdo_(sdo), retries_(retries) {
}

Identity Reader::identify() {
    Identity id;
    const auto field = [&](uint8_t sub) {
        auto value = sdo_.upload_u32(0x1018, sub);
        if (!value) {
            throw DumpError(fmt::format("node {}: reading 0x1018:{:02X}: {}", sdo_.node_id(), sub,
                                        canopen::to_string(value.error())));
        }
        return *value;
    };
    id.vendor = field(1);
    id.product = field(2);
    if (id.vendor != kGrayhillVendorId || id.product != kKeypadProductCode) {
        throw DumpError(fmt::format("node {} is vendor 0x{:08X} product 0x{:08X}, not a Grayhill 3K keypad "
                                    "(0x{:08X} 0x{:08X}); nothing was written to it",
                                    sdo_.node_id(), id.vendor, id.product, kGrayhillVendorId, kKeypadProductCode));
    }
    id.revision = field(3);
    id.serial = field(4);
    identified_ = true;
    return id;
}

void Reader::arm(Memory memory, uint32_t address) {
    // The address first: the command copies it into the pointer when it is written.
    if (auto r = sdo_.download_u32(kServiceObject, kServiceDataSub, address); !r) {
        throw DumpError(fmt::format("setting the read address: {}", canopen::to_string(r.error())));
    }
    if (auto r = sdo_.download_u32(kServiceObject, kServiceCommandSub, read_command(memory)); !r) {
        throw DumpError(fmt::format("arming the {} read: {}", memory_name(memory), canopen::to_string(r.error())));
    }
}

std::vector<uint8_t> Reader::read(Memory memory, uint32_t from, uint32_t length,
                                  const std::function<void(uint32_t)>& progress) {
    if (!identified_) {
        throw DumpError("read before identify(): the device has not been confirmed to be a keypad");
    }
    if (from % 4 != 0 || length % 4 != 0 || from > memory_size(memory) || length > memory_size(memory) - from) {
        throw DumpError(fmt::format("{} bytes from 0x{:04X} is not a dword-aligned range inside the {} ({} bytes)",
                                    length, from, memory_name(memory), memory_size(memory)));
    }

    std::vector<uint8_t> out;
    out.reserve(length);
    unsigned failures = 0;
    bool armed = false;
    while (out.size() < length) {
        const uint32_t address = from + static_cast<uint32_t>(out.size());
        try {
            if (!armed) {
                arm(memory, address);
                armed = true;
            }
        } catch (const DumpError&) {
            if (++failures > retries_) {
                throw;
            }
            ++retried_;
            bus_.poll(sdo_.timeout());
            continue;
        }

        auto dword = sdo_.upload(kServiceObject, kServiceDataSub);
        if (dword && dword->expedited && dword->size() == 4) {
            out.insert(out.end(), dword->bytes.begin(), dword->bytes.end());
            failures = 0;
            if (progress) {
                progress(static_cast<uint32_t>(out.size()));
            }
            continue;
        }
        if (dword) {
            throw DumpError(fmt::format("reading {} at 0x{:04X}: {} {} bytes, not 4 expedited", memory_name(memory),
                                        address, dword->expedited ? "expedited" : "segmented", dword->size()));
        }
        // An abort is the device saying no: this firmware has no such service, and asking again will not change that.
        if (dword.error().kind == canopen::SdoError::Kind::Abort || ++failures > retries_) {
            throw DumpError(fmt::format("reading {} at 0x{:04X}: {}", memory_name(memory), address,
                                        canopen::to_string(dword.error())));
        }
        // Whether the unit served it or not, its pointer may have moved. Let a late reply arrive and be ignored,
        // then re-arm at the address still wanted.
        ++retried_;
        bus_.poll(sdo_.timeout());
        armed = false;
    }
    return out;
}

bool application_checksum_ok(const std::vector<uint8_t>& flash) {
    if (flash.size() < kApplicationEnd) {
        return false;
    }
    uint16_t sum = 0;
    for (size_t i = 0; i < kApplicationEnd; i += 2) {
        sum = static_cast<uint16_t>(sum + (flash[i] | (flash[i + 1] << 8)));
    }
    return sum == 0;
}

bool bootloader_requested(const std::vector<uint8_t>& eeprom) {
    return eeprom.size() > kBootFlagAddress && eeprom[kBootFlagAddress] == 0xFF;
}

}  // namespace grayhill_flash_dump
