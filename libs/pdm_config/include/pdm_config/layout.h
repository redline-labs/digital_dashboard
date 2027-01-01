// SPDX-License-Identifier: GPL-3.0-or-later
//
// Where the PDM firmware (1.9x) finds its configuration, and what is in it.
// Addresses are the MC68HC908GZ60's; multi-byte values are big-endian.
#ifndef PDM_CONFIG_LAYOUT_H
#define PDM_CONFIG_LAYOUT_H

#include <cstddef>
#include <cstdint>

namespace pdm_config::layout
{

// --- flash, as the unit divides it up ----------------------------------------
inline constexpr uint16_t kFactory = 0x0462;       // to the end of the block
inline constexpr uint16_t kFactorySerial = 0x0464;
inline constexpr uint16_t kFactoryModel = 0x0467;  // 0 PDM32, 1 PDM16, 2 PDM30, 3 PDM15
inline constexpr uint32_t kFactoryEnd = 0x0500;
inline constexpr uint16_t kUnlockA = 0x0480;       // the password record, inside the factory block
inline constexpr uint16_t kConfig = 0x1E20;
inline constexpr uint16_t kUnlockB = 0x7A80;       // its other copy
inline constexpr uint16_t kCurrentCal = 0x7B00;
inline constexpr uint32_t kFlash2End = 0x8000;
inline constexpr size_t kFlashPage = 0x80;

// What a configuration may occupy, the copy PDM Manager stores behind it
// included. The firmware accepts an erase as far as kFlash2End, which would
// take the password record and the unit's own calibration with it: nothing here
// may ever ask for more than this.
inline constexpr uint32_t kConfigLimit = 0x5C60;
static_assert(kConfig + kConfigLimit == kUnlockB);

// --- the configuration block -------------------------------------------------
inline constexpr uint8_t kConfigFormat = 9; // [0] = 0, [1] = this, [2..3] = length, CRC in the last 2
inline constexpr uint16_t kCanRxDefs = 0x1E24;          // 7 MSCAN identifiers
inline constexpr uint16_t kCanRxTimeouts = 0x1E40;      // 7, x 100 ms
inline constexpr uint16_t kCanRxTimeoutEnable = 0x1E47;
inline constexpr uint16_t kUserTxMsg0 = 0x1E48;         // 4; byte 0 = rate (0: off)
inline constexpr size_t kUserTxMsgBytes = 0x2D;
inline constexpr uint16_t kStreamIdrs = 0x1EFC;         // 6 MSCAN identifiers: 0x500..0x505
inline constexpr uint16_t kStreamRate = 0x1F14;         // x 10 ms
inline constexpr uint16_t kStreamEnable = 0x1F15;       // bit n: message group n
inline constexpr uint16_t kOutputConfig = 0x1F16;       // 32
inline constexpr size_t kOutputConfigBytes = 13;
inline constexpr uint16_t kLogicCodeLengths = 0x20B6;   // 200: pointer increments before each call
inline constexpr uint16_t kLogicInvert = 0x217E;        // 200
// The number of input pins. While asleep the firmware evaluates only this many
// operations, which is why an input's own operation is always among the first.
inline constexpr uint16_t kInputCount = 0x2246;
inline constexpr uint16_t kInputStateChannels = 0x2247; // 23 x 8-bit channel index
inline constexpr uint16_t kUnknown225E = 0x225E;        // always 15000
inline constexpr uint16_t kFaultResetChannel = 0x2260;  // index hi, lo, mask
inline constexpr uint16_t kOutputShedChannel = 0x2263;  // index hi, lo, mask
inline constexpr uint16_t kOutput9Interlock = 0x2266;
inline constexpr uint16_t kKeypads = 0x2267;            // 4
inline constexpr size_t kKeypadBytes = 0x13;
inline constexpr uint16_t kCanFilter = 0x22B3;          // identifier, then mask
inline constexpr uint16_t kCanTxEnableChannel = 0x22BB; // index hi, lo, mask (every 100 ms)
inline constexpr uint16_t kSkipModelCheck = 0x22BE;
inline constexpr uint16_t kCompiledLogic = 0x22BF;      // JSR ,X per operation

// One output's record.
inline constexpr size_t kOutChannelHi = 0;
inline constexpr size_t kOutChannelLo = 1;
inline constexpr size_t kOutMask = 2;
inline constexpr size_t kOutFailsafe = 3;
inline constexpr size_t kOutTimeoutMask = 4;
inline constexpr size_t kOutI2tScaleHi = 5;   // s = min((I * scale) >> 8, 0xFFF); 0: no I^2t
inline constexpr size_t kOutI2tScaleLo = 6;
inline constexpr size_t kOutRetryDelayHi = 7; // x 20 ms
inline constexpr size_t kOutRetryDelayLo = 8;
inline constexpr size_t kOutRetries = 9;      // 0xFF: unlimited
inline constexpr size_t kOutI2tDivisor = 11;  // level = (acc >> 4) / divisor: ~1.6 s per unit
inline constexpr size_t kOutFlags = 12;

inline constexpr size_t kInputs = 23;
inline constexpr size_t kOutputs = 32;
inline constexpr size_t kHighCurrentOutputs = 8;
inline constexpr size_t kLogicChannels = 200;
inline constexpr size_t kCanRxMessages = 7;
inline constexpr size_t kCanTxMessages = 4;
inline constexpr size_t kKeypadCount = 4;

// --- the channel table, as indices into it -----------------------------------
inline constexpr uint16_t kChFalse = 0;
inline constexpr uint16_t kChTrue = 1;
inline constexpr uint16_t kChBattery = 2;
inline constexpr uint16_t kCh9V5 = 3;
inline constexpr uint16_t kChTemperature = 4;
inline constexpr uint16_t kChAnyFault = 5;
inline constexpr uint16_t kChTotalCurrent = 6;
inline constexpr uint16_t kChCanTimeout = 7;
inline constexpr uint16_t kChLogic = 0x008;
inline constexpr uint16_t kChInputVoltage = 0x0D0;
inline constexpr uint16_t kChOutputVoltage = 0x0E7;
inline constexpr uint16_t kChOutputCurrent = 0x107;
inline constexpr uint16_t kChOutputLoad = 0x127;
inline constexpr uint16_t kChCanInput = 0x147;
inline constexpr uint16_t kChOutputStatus = 0x17F; // bit 0 on, 1 fault, 2 over current, 3 retries done
inline constexpr uint16_t kChKeypadButtons = 0x19F;
inline constexpr uint16_t kChKeypadValid = 0x1AB;
static_assert(kChLogic + kLogicChannels == kChInputVoltage);
static_assert(kChInputVoltage + kInputs == kChOutputVoltage);
static_assert(kChCanInput + 8 * kCanRxMessages == kChOutputStatus);

// --- what a compiled operation is called with --------------------------------
// JSR ,X with the operation's debounced state in A bit 0. It returns the new raw
// state in A; bit 7 set means it has written its channel itself.
inline constexpr uint8_t kZpChannels = 0x40; // pointer to the channel table
inline constexpr uint8_t kZpLimit = 0x42;    // 16 bits: debounce time of the pending change, x 20 ms
inline constexpr uint8_t kZpMemory = 0x44;   // pointer to a byte per operation
inline constexpr uint8_t kZpTimers = 0x46;   // pointer to a 16-bit timer per operation
inline constexpr uint8_t kZpTimeouts = 0x48; // bit n: CAN message n has timed out; bit 7 never is
inline constexpr uint8_t kZpOperands = 0x49; // 2 bytes, then 8 of scratch
inline constexpr uint8_t kZpScratch = 0x4B;

} // namespace pdm_config::layout

#endif // PDM_CONFIG_LAYOUT_H
