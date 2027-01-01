#include "mk60e5/board/eeprom_image.h"

#include <cstddef>
#include <utility>

#include "mk60e5/board/eeprom.h"

namespace sim::mk60e5 {

namespace {

// The cells, written by value.
class Image {
   public:
    void put(uint32_t address, uint8_t value) {
        cells_.at(address) = eeprom_cell(value);
    }
    void put(uint32_t address, std::span<const uint8_t> values) {
        for (const uint8_t value : values) {
            put(address++, value);
        }
    }
    // A record of a valve's data: its check byte (every byte plus one, exclusive-ored), that complemented, the data.
    void put_checked(uint32_t address, std::span<const uint8_t> values) {
        uint8_t check = 0;
        for (const uint8_t value : values) {
            check ^= uint8_t(value + 1);
        }
        put(address, check);
        put(address + 1, uint8_t(~check));
        put(address + 2, values);
    }
    std::vector<uint8_t> take() {
        return std::move(cells_);
    }

   private:
    std::vector<uint8_t> cells_ = std::vector<uint8_t>(Eeprom::kSizeBytes, 0xFF);
};

// What the unit's end-of-line learning stores of the valves of plant/valve_characteristic.h: it was run here on the
// standing car. Without them (erased, the curves are 0) the software drives the inlets with 8 to 100 mA, which their
// regulator takes for off, and reports a coil fault within a dozen brakings; and the USVs' zero steps divide by zero.
//
// The USVs, front and rear: the current that holds each pressure, in units of 2000/255 mA.
constexpr uint32_t kUsvRecord = 0x281;
constexpr std::array<std::array<uint8_t, 8>, 2> kUsvBar = {{
    {0, 9, 19, 38, 58, 78, 120, 170},
    {0, 9, 18, 38, 58, 78, 120, 170},
}};
constexpr std::array<std::array<uint8_t, 8>, 2> kUsvCurrents = {{
    {50, 54, 59, 65, 71, 77, 88, 104},
    {51, 55, 59, 66, 72, 78, 89, 103},
}};
// The inlets, front left, front right, rear left, rear right: the current in mA that holds 0, 20, 50, 90 and 140 bar.
constexpr uint32_t kInletRecord = 0x2A3;
constexpr std::array<std::array<uint16_t, 5>, 4> kInletMilliamps = {{
    {221, 261, 322, 404, 498},
    {196, 247, 324, 411, 497},
    {209, 239, 285, 347, 412},
    {196, 232, 287, 350, 420},
}};

void put_learned_valves(Image& image) {
    std::vector<uint8_t> usvs;
    for (const auto* table : {&kUsvBar, &kUsvCurrents}) {
        for (const auto& usv : *table) {
            usvs.insert(usvs.end(), usv.begin(), usv.end());
        }
    }
    image.put_checked(kUsvRecord, usvs);

    std::vector<uint8_t> inlets;
    for (const auto& wheel : kInletMilliamps) {
        for (const uint16_t milliamps : wheel) {
            inlets.push_back(uint8_t(milliamps >> 8));
            inlets.push_back(uint8_t(milliamps & 0xFF));
        }
    }
    image.put_checked(kInletRecord, inlets);
}

// The brakes' temperatures when the unit was last switched off, cold, the time and the check bytes of both. An erased
// record makes the software take the brakes for hot for many minutes, and it brakes no spinning wheel then.
void put_cold_brakes(Image& image) {
    constexpr uint32_t kTemperatures = 0x182;
    constexpr uint32_t kTimeCheck = 0x18B;
    constexpr uint8_t kCold = 0x10;
    image.put(kTemperatures, std::array<uint8_t, 5>{kCold, kCold, kCold, kCold, 0x01});
    image.put(kTimeCheck, 0x01);
}

// Fresh brake pads, front and rear, for the service display: two parts of ten bytes and a third, each with its check.
void put_fresh_pads(Image& image) {
    image.put(0x12C, std::array<uint8_t, 31>{
                         0x28, 0xD5, 0x20, 0x20, 0x7C, 0x68, 0xEA,  //
                         0x28, 0xD5, 0x20, 0x20, 0x7C, 0x68, 0x00, 0x00, 0x00,
                         0x00, 0x1E, 0x84, 0x80, 0x26, 0x25, 0xA0, 0x51,  //
                         0x01, 0x01, 0x64, 0x64, 0x00, 0x00, 0x01,
                     });
}

}  // namespace

std::vector<uint8_t> taught_eeprom(std::span<const uint8_t> data_flash) {
    Image image;
    for (uint32_t k = 0; k < Eeprom::kSizeBytes && kEepromDefaultsOffset + k < data_flash.size(); k++) {
        if (const uint8_t value = data_flash[kEepromDefaultsOffset + k]; value != 0xFF) {
            image.put(k, value);
        }
    }

    put_learned_valves(image);
    put_cold_brakes(image);
    constexpr uint32_t kVin = 0x0EB;
    for (uint32_t k = 0; k < kVinTail.size(); k++) {
        image.put(kVin + k, uint8_t(kVinTail[k]));
    }

    image.put(0x44B, 0x01);                                            // the check byte of a coding of zeros
    image.put(0x14E, 0x5A);                                            // a mark that its block is valid
    image.put(0x160, std::array<uint8_t, 2>{0xB7, 0xAD});              // the check of the sensors' offsets, all 0
    image.put(0x510, 0xFF);                                            // and of the tyre pressure data, all 0
    image.put(0x0F5, std::array<uint8_t, 4>{0x12, 0x34, 0x56, 0x78});  // the steering angle sensor's identity
    put_fresh_pads(image);
    return image.take();
}

}  // namespace sim::mk60e5
