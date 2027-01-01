// The frames that the car's other ECUs send on the two buses the unit is on, with the alive counters and the checksums
// that BMW puts into them.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace sim::mk60e5 {

enum class Bus : uint8_t { PtCan, FCan };  // the powertrain's and the chassis's, CAN modules 0 and 1
inline constexpr size_t kBuses = 2;

// Who sends a frame, by the car's CAN matrix. Others: the ECUs of the frames whose sender is not known.
enum class Neighbour : uint8_t { Dme, Gearbox, Cas, SteeringAngleSensor, SensorCluster, Others };
inline constexpr std::array<std::string_view, 6> kNeighbourNames{"dme",          "gearbox",        "cas",
                                                                 "steer_sensor", "sensor_cluster", "others"};

enum class Nibble : uint8_t { Low, High };

// A counter that goes up by one with each frame, from 0 to `last` and round.
struct AliveCounter {
    uint8_t byte;
    Nibble nibble;
    uint8_t last = 14;  // BMW's never sends 15
};

enum class ChecksumKind : uint8_t {
    None,
    Sum8,     // the identifier and the bytes added up, the carries added in
    Sum4,     // its two halves added
    CrcJ1850  // of the bytes before it
};
struct Checksum {
    ChecksumKind kind = ChecksumKind::None;
    uint8_t byte = 0;
    Nibble nibble = Nibble::Low;  // of Sum4
};

using Payload = std::array<uint8_t, 8>;

struct CarFrame {
    Bus bus;
    uint16_t id;
    uint8_t length;
    Neighbour sender;
    uint32_t period_us;
    uint32_t first_us;  // after the start
    Payload data{};     // where nothing is filled in
    AliveCounter alive{.byte = kNoCounter, .nibble = Nibble::Low};
    Checksum checksum{};
    bool sent_without_ignition = false;

    static constexpr uint8_t kNoCounter = 0xFF;
    constexpr bool counts() const {
        return alive.byte != kNoCounter;
    }
};

namespace can_id {
inline constexpr uint16_t kEngineTorque = 0x0A8;
inline constexpr uint16_t kEngineDrag = 0x0A9;
inline constexpr uint16_t kEngineSpeed = 0x0AA;
inline constexpr uint16_t kTorqueRequest = 0x0B6;  // the unit's
inline constexpr uint16_t kGearbox = 0x0BA;
inline constexpr uint16_t kTerminalStatus = 0x130;
inline constexpr uint16_t kVin = 0x380;
inline constexpr uint16_t kSelfTestRequest = 0x080;  // the unit's, to the sensor cluster
inline constexpr uint16_t kSteeringAngle = 0x0C9;
inline constexpr uint16_t kYawAndLateral = 0x0CD;
inline constexpr uint16_t kLongitudinal = 0x0D1;
inline constexpr uint16_t kSelfTestAnswer = 0x0D4;
}  // namespace can_id

inline constexpr uint32_t kMs = 1000;
inline constexpr std::array kCarFrames = std::to_array<CarFrame>({
    {Bus::PtCan, can_id::kEngineTorque, 8, Neighbour::Dme, 10 * kMs, 0, {}, {1, Nibble::Low}, {ChecksumKind::Sum8, 0}},
    {Bus::PtCan,
     can_id::kEngineDrag,
     8,
     Neighbour::Dme,
     10 * kMs,
     1 * kMs,
     {},
     {1, Nibble::Low},
     {ChecksumKind::Sum8, 0}},
    {Bus::PtCan,
     can_id::kEngineSpeed,
     8,
     Neighbour::Dme,
     10 * kMs,
     2 * kMs,
     {0, 0, 0, 0, 0xB8, 0x0B},
     {1, Nibble::Low},
     {ChecksumKind::Sum8, 0}},
    {Bus::PtCan,
     can_id::kGearbox,
     8,
     Neighbour::Gearbox,
     20 * kMs,
     3 * kMs,
     {0x03},
     {6, Nibble::Low},
     {ChecksumKind::Sum8, 5}},
    {Bus::PtCan,
     can_id::kTerminalStatus,
     5,
     Neighbour::Cas,
     100 * kMs,
     4 * kMs,
     {0x45, 0x42, 0x21, 0x8F},
     {4, Nibble::Low},
     {ChecksumKind::Sum4, 4, Nibble::High},
     true},
    {Bus::PtCan,
     0x308,
     3,
     Neighbour::Others,
     100 * kMs,
     5 * kMs,
     {0, 0x55, 0x05},
     {0, Nibble::High},
     {ChecksumKind::Sum4, 0, Nibble::Low}},
    {Bus::PtCan,
     0x399,
     5,
     Neighbour::Others,
     100 * kMs,
     6 * kMs,
     {},
     {0, Nibble::High},
     {ChecksumKind::Sum4, 0, Nibble::Low}},
    {Bus::PtCan, 0x0AC, 8, Neighbour::Others, 20 * kMs, 8 * kMs},
    {Bus::PtCan, 0x0B4, 8, Neighbour::Others, 20 * kMs, 9 * kMs},
    {Bus::PtCan, 0x0D5, 6, Neighbour::Others, 20 * kMs, 11 * kMs},
    {Bus::PtCan, 0x1B4, 8, Neighbour::Others, 100 * kMs, 12 * kMs},
    {Bus::PtCan, 0x310, 7, Neighbour::Others, 1000 * kMs, 13 * kMs},
    {Bus::PtCan, 0x330, 8, Neighbour::Others, 1000 * kMs, 14 * kMs},
    {Bus::PtCan, 0x2E4, 2, Neighbour::Others, 1000 * kMs, 15 * kMs},
    {Bus::PtCan, 0x226, 5, Neighbour::Others, 1000 * kMs, 16 * kMs},
    {Bus::PtCan, 0x3B0, 2, Neighbour::Others, 1000 * kMs, 17 * kMs, {0x01}},
    {Bus::PtCan,
     can_id::kVin,
     7,
     Neighbour::Others,
     500 * kMs,
     18 * kMs,
     {'A', 'B', '1', '2', '3', '4', '5'},
     {CarFrame::kNoCounter, Nibble::Low},
     {},
     true},
    {Bus::FCan,
     can_id::kYawAndLateral,
     8,
     Neighbour::SensorCluster,
     10 * kMs,
     500 * kMs,
     {},
     {6, Nibble::High, 15},
     {ChecksumKind::CrcJ1850, 7}},
    {Bus::FCan,
     can_id::kLongitudinal,
     8,
     Neighbour::SensorCluster,
     10 * kMs,
     501 * kMs,
     {},
     {6, Nibble::High, 15},
     {ChecksumKind::CrcJ1850, 7}},
    {Bus::FCan,
     can_id::kSelfTestAnswer,
     8,
     Neighbour::SensorCluster,
     10 * kMs,
     502 * kMs,
     {},
     {6, Nibble::High, 15},
     {ChecksumKind::CrcJ1850, 7}},
    {Bus::FCan,
     can_id::kSteeringAngle,
     8,
     Neighbour::SteeringAngleSensor,
     10 * kMs,
     503 * kMs,
     {},
     {2, Nibble::High},
     {},
     true},
});
static_assert(std::ranges::all_of(kCarFrames, [](const CarFrame& f) {
    const bool counter_fits = !f.counts() || (f.alive.byte < f.length && f.alive.last <= 15);
    return f.length <= 8 && f.period_us > 0 && counter_fits &&
           (f.checksum.kind == ChecksumKind::None || f.checksum.byte < f.length) &&
           std::ranges::count_if(kCarFrames, [&f](const CarFrame& g) { return g.bus == f.bus && g.id == f.id; }) == 1;
}));

uint8_t sum8(uint16_t id, std::span<const uint8_t> bytes);
uint8_t sum4(uint16_t id, std::span<const uint8_t> bytes);
uint8_t crc_j1850(std::span<const uint8_t> bytes);

// The payload with the counter at `count` and the checksum over it.
Payload stamped(const CarFrame& frame, Payload data, uint8_t count);
constexpr uint8_t count_after(const AliveCounter& alive, uint8_t count) {
    return count >= alive.last ? uint8_t{0} : uint8_t(count + 1);
}

}  // namespace sim::mk60e5
