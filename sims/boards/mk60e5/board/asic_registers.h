// The registers of the valve and sensor ASIC, as a unit reads them (measured, November 2026). An address here is the
// register's; the word that writes it has bit 2 set as well (kWriteBit). docs/sims/mk60e5-asic.md has the map.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace sim::mk60e5::asic_reg {

inline constexpr size_t kCount = 128;
inline constexpr uint32_t kWriteBit = 4;
inline constexpr uint16_t kDataMask = 0x3FF;  // a frame, a register and an ADC reading are 10 bits wide

constexpr uint32_t index(uint32_t address) {
    return address >> 3;
}

// Reads 0x0AE. A write is a command: bit 0 resets the ASIC, the others change nothing seen.
inline constexpr uint32_t kIdentification = 0x008;
inline constexpr uint16_t kIdentificationValue = 0x0AE;
inline constexpr uint16_t kSoftResetBit = 0x001;

inline constexpr uint32_t kSenseReference = 0x030;  // what the sense converter compares the selected node with
inline constexpr uint32_t kSenseMux = 0x038;        // written: the selected driver output; read: its node
inline constexpr uint32_t kRailAdc = 0x050;         // the valve rail
inline constexpr uint32_t kPadWearA = 0x060;
inline constexpr uint32_t kBatteryAdc = 0x090;
inline constexpr uint32_t kPumpMotorAdc = 0x098;  // the pump motor's terminal
inline constexpr uint32_t kPadWearB = 0x0D8;

// 0x00F: the rail's ADC converts every 125 us. It is not known what other values do; they count as the power-up one,
// 115.5 us.
inline constexpr uint32_t kAdcPeriod = 0x100;
inline constexpr uint16_t kAdcPeriodConfigured = 0x00F;

// Written: the current level of an HSV in bits 7:0. Read: always 10, the current read-back of no current.
inline constexpr uint32_t kSuctionLevelFront = 0x110;
inline constexpr uint32_t kSuctionLevelRear = 0x138;

// Configuration of the input and regulator channels. Only the four of kRegulatorConfiguration are understood.
inline constexpr uint32_t kChannelConfigFirst = 0x150;
inline constexpr uint32_t kChannelConfigLast = 0x1D8;

// Four bits. Bit 3 also reads set after a write with bits 2:0 at 0.
inline constexpr uint32_t kMode238 = 0x238;
inline constexpr uint16_t kMode238Bits = 0x00F;
inline constexpr uint16_t kMode238ZeroFlag = 0x008;
inline constexpr uint16_t kMode238LowBits = 0x007;

// The CAN transceivers: their mode, whose bits 0 and 5 read 0 (commands, most likely), and their enable. A write with
// bits 7 and 4 set switches both on, any other off; it reads bit 7 in the safety monitor's error and bit 6 while on.
inline constexpr uint32_t kCanMode = 0x240;
inline constexpr uint16_t kCanModeCommandBits = 0x021;
inline constexpr uint32_t kCanEnable = 0x248;
inline constexpr uint16_t kCanEnableBits = 0x090;
inline constexpr uint16_t kCanEnableReadsError = 0x080;
inline constexpr uint16_t kCanEnableReadsOn = 0x040;

// The voltage regulator's self-hold; a write with bit 5 releases it (regulator.h). What it reads: hold_reading_after.
inline constexpr uint32_t kHold = 0x260;
inline constexpr uint16_t kHoldRelease = 1u << 5;

// 0x010: after a wrong byte the safety monitor runs on for 5 ms before it resets. Bit 0 reads set; whether a write can
// clear it is not measured.
inline constexpr uint32_t kMonitorResetDelay = 0x2C8;
inline constexpr uint16_t kMonitorResetDelayConfigured = 0x010;
inline constexpr uint16_t kMonitorResetDelayReadsSet = 0x001;

// Written 0x001: the safety monitor's replies lose the bits 0x14 of their first byte.
inline constexpr uint32_t kMonitorReplies = 0x2D0;
inline constexpr uint16_t kMonitorRepliesConfigured = 0x001;
// Read: the state of the supplies. Bits 9 and 6:3 latch until the next transfer of the register.
inline constexpr uint32_t kSupplyStatus = kMonitorReplies;
inline constexpr uint16_t kRepliesReadsConfigured = 0x001;
inline constexpr uint16_t kSupplyBelow9V9 = 0x018;
inline constexpr uint16_t kSupplyBelow7V4 = 0x020;  // 8.25 V once 0x001 was written
inline constexpr uint16_t kSupplyBelow6V6 = 0x040;
inline constexpr uint16_t kOverVoltage = 0x080;  // latched until the safety monitor has reported it
inline constexpr uint16_t kIgnitionLow = 0x100;
inline constexpr uint16_t kSupplyBelow7V9 = 0x200;
inline constexpr uint16_t kSupplyBitsPowerOn = kSupplyBelow9V9 | kSupplyBelow7V4 | kSupplyBelow6V6 | kSupplyBelow7V9;

// The filters of the stage's status (stage_status.h): bit 3 of the one delays its bit 0, bit 4 of the other its bit 2.
inline constexpr uint32_t kRelayFilter = 0x2E0;
inline constexpr uint16_t kRelayFilterSlowBit = 0x008;
inline constexpr uint32_t kPumpOpenLoadFilter = 0x2E8;
inline constexpr uint16_t kPumpOpenLoadFilterSlowBit = 0x010;

// Written: the output control (OutputControl in valves.h). Read: the stage's status.
inline constexpr uint32_t kOutputControl = 0x2F0;
inline constexpr uint16_t kOutputBit4 = 1u << 4;  // an output without a load
inline constexpr uint32_t kStageStatus = kOutputControl;
inline constexpr uint16_t kStageRelayUnanswered = 1u << 0;
inline constexpr uint16_t kStagePumpOpenLoad = 1u << 2;
inline constexpr uint16_t kStageTestSupplyLoaded = 1u << 3;
inline constexpr uint16_t kStageOutputBit4OpenLoad = 1u << 4;
inline constexpr uint16_t kStageNoPumpCurrent = 1u << 6;
inline constexpr uint16_t kStageWrittenBit7 = 1u << 7;  // as it was written

// Cells that keep what is written and do nothing known.
inline constexpr std::array<uint32_t, 4> kStorageCells = {0x2F8, 0x300, 0x308, 0x310};

// ---------------------------------------------------------------------- the current regulators' configuration

// Without these words a regulated valve holds less than its setpoint for 3 to 40 ms and then decays to a floor. None of
// the other configuration registers matters to it. Each word counts once it has been written with its value, until the
// supply is lost or the ASIC reset. What another value does to it after that:
enum class ConfigOverwrite : uint8_t {
    Unconfigures,  // the same as never written
    Ignored,       // nothing: the word is an enable
    Detunes,       // the regulators still hold their setpoint, with a wider swing
};
struct ConfigWord {
    uint32_t address;
    uint16_t value;
    uint16_t valves;  // bit n: valve n needs it
    ConfigOverwrite overwrite;
};
inline constexpr std::array<ConfigWord, 4> kRegulatorConfiguration = {{
    {0x190, 0x015, 0x300, ConfigOverwrite::Ignored},
    {0x188, 0x2C5, 0x300, ConfigOverwrite::Detunes},
    {0x1B0, 0x1E5, 0x003, ConfigOverwrite::Unconfigures},
    {0x1C8, 0x1E5, 0x00C, ConfigOverwrite::Unconfigures},
}};

// ---------------------------------------------------------------------- the register file

enum class Access : uint8_t {
    Stored,        // reads what was written, through the write mask
    ReadConstant,  // reads its power-up value whatever is written
    WriteOnly,     // reads 0
};
struct RegisterSpec {
    uint16_t power_up = 0;
    uint16_t write_mask = kDataMask;
    Access access = Access::Stored;
};

// The registers that are not 0 at power-up, or do not store all ten bits.
struct RegisterEntry {
    uint32_t address;
    RegisterSpec spec;
};
inline constexpr std::array kRegisterEntries = {
    RegisterEntry{kIdentification, {kIdentificationValue, kDataMask, Access::ReadConstant}},
    RegisterEntry{0x048, {.power_up = 0x3FF}},
    RegisterEntry{kAdcPeriod, {.power_up = 0x008}},
    RegisterEntry{0x108, {0x0FF, 0x0FF}},
    RegisterEntry{kSuctionLevelFront, {10, kDataMask, Access::ReadConstant}},
    RegisterEntry{kSuctionLevelRear, {10, kDataMask, Access::ReadConstant}},
    RegisterEntry{0x150, {0x01B, 0x03F}},
    RegisterEntry{0x158, {0x01B, 0x0FF}},
    RegisterEntry{0x160, {0x01B, 0x03F}},
    RegisterEntry{0x168, {0x01B, 0x03F}},
    RegisterEntry{0x170, {.power_up = 0x200}},
    // Three words for each of six channels, and a seventh group of four.
    RegisterEntry{0x180, {.power_up = 0x180}},
    RegisterEntry{0x188, {.power_up = 0x280}},
    RegisterEntry{0x198, {.power_up = 0x1DC}},
    RegisterEntry{0x1A0, {.power_up = 0x2B0}},
    RegisterEntry{0x1A8, {.power_up = 0x00F}},
    RegisterEntry{0x1B0, {.power_up = 0x180}},
    RegisterEntry{0x1B8, {.power_up = 0x280}},
    RegisterEntry{0x1C8, {.power_up = 0x180}},
    RegisterEntry{0x1D0, {.power_up = 0x280}},
    RegisterEntry{0x1E0, {.power_up = 0x3D4}},
    RegisterEntry{0x1E8, {.power_up = 0x01B}},
    RegisterEntry{0x1F0, {.power_up = 0x180}},
    RegisterEntry{0x1F8, {.power_up = 0x280}},
    RegisterEntry{0x218, {.write_mask = 0x1FF}},
    RegisterEntry{0x220, {.access = Access::WriteOnly}},
    RegisterEntry{kMode238, {0x008, kMode238Bits}},
    RegisterEntry{0x258, {.power_up = 0x020}},
    RegisterEntry{kHold, {.power_up = 0x088}},
    RegisterEntry{0x268, {.power_up = 0x0FF}},
    RegisterEntry{0x270, {.write_mask = 0x1FF}},
    RegisterEntry{0x280, {.power_up = 0x3F0}},
    RegisterEntry{0x288, {.power_up = 0x300}},
    RegisterEntry{0x298, {.power_up = 0x00F}},
    RegisterEntry{kMonitorResetDelay, {.power_up = 0x001}},
    RegisterEntry{kRelayFilter, {.power_up = 0x0EF}},
    RegisterEntry{kPumpOpenLoadFilter, {.power_up = 0x007}},
};
inline constexpr std::array<RegisterSpec, kCount> kRegisterFile = [] {
    std::array<RegisterSpec, kCount> file{};
    for (const RegisterEntry& entry : kRegisterEntries) {
        file[index(entry.address)] = entry.spec;
    }
    return file;
}();

// The soft reset leaves these at 0 and the others at their power-up value.
inline constexpr std::array<uint32_t, 2> kSoftResetCleared = {kCanMode, kMode238};

// What kHold reads after `written`, having read `reading`: bits 2:0 in place and 5:3 one place up. Its bit 3 is a flag
// that written bit 0 sets and bit 1 clears, its bit 7 one that bit 3 sets and bit 4 clears; clearing wins.
constexpr uint16_t hold_reading_after(uint16_t reading, uint16_t written) {
    const auto flag = [&](uint16_t flag_bit, uint16_t set_by, uint16_t cleared_by) -> unsigned {
        if ((written & cleared_by) != 0) {
            return 0;
        }
        return (written & set_by) != 0 ? flag_bit : reading & flag_bit;
    };
    return uint16_t((written & 0x007u) | (written & 0x038u) << 1 | flag(0x008, 0x001, 0x002) |
                    flag(0x080, 0x008, 0x010));
}

}  // namespace sim::mk60e5::asic_reg
