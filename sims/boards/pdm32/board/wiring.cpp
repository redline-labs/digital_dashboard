#include "pdm32/board/wiring.h"

#include <algorithm>

namespace sim::pdm32 {

using gz60::Port;

constexpr std::array<Pin, 32> kOutputPins = {{
    {Port::D, 6}, {Port::D, 7},                                                          // O1-O2
    {Port::E, 0}, {Port::E, 1}, {Port::E, 2}, {Port::E, 3}, {Port::E, 4}, {Port::E, 5},  // O3-O8
    {Port::F, 4}, {Port::F, 5}, {Port::F, 6}, {Port::F, 7},                              // O9-O12
    {Port::D, 4}, {Port::D, 5},                                                          // O13-O14
    {Port::F, 0}, {Port::F, 1}, {Port::F, 2}, {Port::F, 3},                              // O15-O18
    {Port::A, 2}, {Port::A, 3}, {Port::A, 4}, {Port::A, 5}, {Port::A, 6}, {Port::A, 7},  // O19-O24
    {Port::C, 2}, {Port::C, 3}, {Port::C, 4}, {Port::C, 5}, {Port::C, 6},                // O25-O29
    {Port::D, 1}, {Port::D, 2}, {Port::D, 3},                                            // O30-O32
}};

constexpr std::array<uint8_t, 360> kAdcScanTable = {
#include "pdm32/board/scan_table.inc"
};

namespace {

// the RAM destinations of the scan: channels of the table at $0114 (libs/pdm_config's layout.h has their order)
constexpr uint16_t kBatteryRaw = 0x0116;
constexpr uint16_t kRailRaw = 0x0117;
constexpr uint16_t kTempRaw = 0x0303;
constexpr uint16_t kInputVoltage = 0x01E4;
constexpr uint16_t kOutputVoltage = 0x01FB;
constexpr uint16_t kOutputCurrent = 0x021B;
constexpr size_t kInputs = 23;

// by channel, then multiplexer address
using SenseMap = std::array<SenseSource, 32 * 32>;

constexpr SenseSource sense_stored_at(uint16_t dest) {
    if (dest == kBatteryRaw) {
        return {Sense::Battery};
    }
    if (dest == kRailRaw) {
        return {Sense::Rail9V5};
    }
    if (dest == kTempRaw) {
        return {Sense::BoardTemp};
    }
    if (dest >= kInputVoltage && dest < kInputVoltage + kInputs) {
        return {Sense::InputVoltage, uint8_t(dest - kInputVoltage)};
    }
    if (dest >= kOutputVoltage && dest < kOutputVoltage + kOutputPins.size()) {
        return {Sense::OutputVoltage, uint8_t(dest - kOutputVoltage)};
    }
    if (dest >= kOutputCurrent && dest < kOutputCurrent + kOutputPins.size()) {
        return {Sense::OutputCurrent, uint8_t(dest - kOutputCurrent)};
    }
    return {};
}

constexpr SenseMap kSenseMap = [] {
    SenseMap map{};
    for (size_t e = 0; e < kAdcScanTable.size(); e += 4) {
        const size_t mux = kAdcScanTable[e] & 0x13u;
        const size_t channel = kAdcScanTable[e + 1] & 0x1Fu;
        map[channel * 32 + mux] = sense_stored_at(uint16_t((kAdcScanTable[e + 2] << 8) | kAdcScanTable[e + 3]));
    }
    // the battery channel reads the battery whatever the address (the scan's first, discarded conversion)
    for (size_t mux = 0; mux < 32; mux++) {
        if (map[2 * 32 + mux].kind == Sense::None) {
            map[2 * 32 + mux] = {Sense::Battery, 0};
        }
    }
    return map;
}();

static_assert([] {
    std::array<std::array<unsigned, 32>, 7> places{};  // by kind, then output or input
    for (const SenseSource& s : kSenseMap) {
        places[size_t(s.kind)][s.index]++;
    }
    const auto each_once = [&](Sense kind, size_t count) {
        return std::ranges::all_of(std::span(places[size_t(kind)]).first(count), [](unsigned n) { return n == 1; });
    };
    return each_once(Sense::OutputVoltage, kOutputPins.size()) && each_once(Sense::OutputCurrent, kOutputPins.size()) &&
           each_once(Sense::InputVoltage, kInputs) && each_once(Sense::Rail9V5, 1) && each_once(Sense::BoardTemp, 1);
}(), "an output or an input is not measured in exactly one place");
static_assert([] {
    for (size_t a = 0; a < kOutputPins.size(); a++) {
        for (size_t b = a + 1; b < kOutputPins.size(); b++) {
            if (kOutputPins[a].port == kOutputPins[b].port && kOutputPins[a].bit == kOutputPins[b].bit) {
                return false;
            }
        }
    }
    return true;
}(), "two outputs have one gate pin");

}  // namespace

SenseSource sense_source(int channel, uint8_t mux) {
    if (channel < 0 || channel >= 32) {
        return {};
    }
    return kSenseMap[size_t(channel) * 32 + (mux & 0x13)];
}

}  // namespace sim::pdm32
