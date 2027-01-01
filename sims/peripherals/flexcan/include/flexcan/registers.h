// The FlexCAN2 register map and its fields (MPC5554 RM, 22.3.3).
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

namespace sim::peripherals::flexcan {

// Offsets from the module's base, in 32-bit words.
inline constexpr uint32_t kMcr = 0x00;  // the high half; MAXMB is the low one
inline constexpr uint32_t kMaxmb = 0x02;
inline constexpr uint32_t kCr = 0x04;
inline constexpr uint32_t kTimer = 0x08;
inline constexpr uint32_t kRxGlobalMask = 0x10;
inline constexpr uint32_t kRx14Mask = 0x14;
inline constexpr uint32_t kRx15Mask = 0x18;
inline constexpr uint32_t kEcr = 0x1C;
inline constexpr uint32_t kEsr = 0x20;
inline constexpr uint32_t kImrh = 0x24;  // buffers 32..63
inline constexpr uint32_t kImrl = 0x28;  // buffers 0..31
inline constexpr uint32_t kIfrh = 0x2C;
inline constexpr uint32_t kIfrl = 0x30;
inline constexpr uint32_t kBuffers = 0x80;
inline constexpr uint32_t kBufferBytes = 16;
inline constexpr uint32_t kIndividualMasks = 0x880;  // one per buffer, on the variants that have them

struct Register {
    std::string_view name;
    uint32_t offset;
    uint32_t reset = 0;     // (MCR's high half: the variant's)
    uint32_t writable = 0;  // the bits a write stores; 0 where the module works the value out itself
};

inline constexpr auto kRegisters = std::to_array<Register>({
    {"MCR", kMcr, 0x0000000F, 0x0000003F},
    {"CR", kCr, 0, 0xFFFFF0FF},
    {"TIMER", kTimer, 0, 0x0000FFFF},
    {"RXGMASK", kRxGlobalMask, 0x1FFFFFFF, 0xFFFFFFFF},
    {"RX14MASK", kRx14Mask, 0x1FFFFFFF, 0xFFFFFFFF},
    {"RX15MASK", kRx15Mask, 0x1FFFFFFF, 0xFFFFFFFF},
    {"ECR", kEcr},
    {"ESR", kEsr},
    {"IMRH", kImrh, 0, 0xFFFFFFFF},
    {"IMRL", kImrl, 0, 0xFFFFFFFF},
    {"IFRH", kIfrh},
    {"IFRL", kIfrl},
});
static_assert(std::ranges::is_sorted(kRegisters, std::ranges::less_equal{}, &Register::offset) &&
                  std::ranges::all_of(kRegisters,
                                      [](const Register& r) {
                                          return r.offset % 4 == 0 && r.offset < kBuffers &&
                                                 (r.reset & ~r.writable) == 0;
                                      }),
              "FlexCAN's register table");

constexpr const Register* find_register(uint32_t offset) {
    for (const Register& r : kRegisters) {
        if (r.offset == offset) {
            return &r;
        }
    }
    return nullptr;
}

// MCR's high half.
class Mcr {
   public:
    static constexpr uint32_t kDisable = 0x8000;  // MDIS
    static constexpr uint32_t kFreezeEnable = 0x4000;
    static constexpr uint32_t kHalt = 0x1000;
    static constexpr uint32_t kNotReady = 0x0800;
    static constexpr uint32_t kWakeInterrupt = 0x0400;  // WAKMSK
    static constexpr uint32_t kSoftReset = 0x0200;
    static constexpr uint32_t kFreezeAck = 0x0100;
    static constexpr uint32_t kSupervisor = 0x0080;
    static constexpr uint32_t kWakeDetect = 0x0040;  // in disable mode another node's frame sets ESR WAKINT
    static constexpr uint32_t kDisableAck = 0x0010;
    static constexpr uint32_t kWakeSource = 0x0008;  // WAKSRC, a filter
    static constexpr uint32_t kDoze = 0x0004;
    static constexpr uint32_t kIndividualMasking = 0x0001;  // BCC
    static constexpr uint32_t kStatus = kNotReady | kFreezeAck | kDisableAck;  // read-only
    // what the MPC5554's has; later ones add to it
    static constexpr uint32_t kBase = kDisable | kFreezeEnable | kHalt | kSoftReset | kStatus;

    constexpr explicit Mcr(uint32_t bits) : bits_(bits) {
    }
    constexpr uint32_t bits() const {
        return bits_;
    }
    constexpr bool disable_requested() const {
        return has(kDisable);
    }
    // in disable mode: the request was granted
    constexpr bool disabled() const {
        return has(kDisableAck);
    }
    // by HALT with FRZ; HALT alone does nothing
    constexpr bool freeze_requested() const {
        return has(kFreezeEnable) && has(kHalt);
    }
    // in freeze mode: the request was granted
    constexpr bool frozen() const {
        return has(kFreezeAck);
    }
    constexpr bool soft_reset_requested() const {
        return has(kSoftReset);
    }
    constexpr bool individual_masks() const {
        return has(kIndividualMasking);
    }
    // the whole module is for supervisors only, not MCR alone: a bus that knows who accesses it asks this
    constexpr bool supervisor_only() const {
        return has(kSupervisor);
    }
    constexpr bool wake_detecting() const {
        return disabled() && has(kWakeDetect);
    }
    constexpr bool wake_interrupt_enabled() const {
        return has(kWakeInterrupt);
    }
    // the module neither sends nor receives
    constexpr bool stopped() const {
        return disabled() || frozen();
    }
    constexpr bool not_receiving() const {
        return stopped() || has(kNotReady);
    }

    // The status bits for the module's state. Disable mode wins: it cannot be frozen while it is disabled.
    constexpr Mcr with_status(bool in_freeze, bool in_disable) const {
        const bool disabled_now = in_disable && disable_requested();
        const bool frozen_now = in_freeze && !disabled_now;
        return Mcr((bits_ & ~kStatus) | (disabled_now ? kDisableAck : 0) | (frozen_now ? kFreezeAck : 0) |
                   (disabled_now || frozen_now ? kNotReady : 0));
    }

   private:
    constexpr bool has(uint32_t bit) const {
        return (bits_ & bit) != 0;
    }
    uint32_t bits_;
};

class Control {
   public:
    static constexpr uint32_t kSystemClock = 0x2000;  // CLK_SRC
    static constexpr uint32_t kBusOffInterrupt = 0x8000;
    static constexpr uint32_t kErrorInterrupt = 0x4000;
    static constexpr uint32_t kLoopBack = 0x1000;
    static constexpr uint32_t kHoldBusOff = 0x0040;  // BOFFREC: no automatic recovery
    static constexpr uint32_t kTimerSync = 0x0020;   // TSYN: a frame received in buffer 0 resets TIMER
    static constexpr uint32_t kLowestBufferFirst = 0x0010;
    static constexpr uint32_t kListenOnly = 0x0008;
    static constexpr uint32_t kTiming = 0xFF3F0007 | kSystemClock;  // (without RJW, which only resynchronises)

    constexpr explicit Control(uint32_t bits) : bits_(bits) {
    }
    constexpr uint32_t bits() const {
        return bits_;
    }
    constexpr bool has(uint32_t bit) const {
        return (bits_ & bit) != 0;
    }
    constexpr uint32_t prescaler() const {
        return (bits_ >> 24) + 1;
    }
    // the time quanta in a bit: the sync segment, PROPSEG, PSEG1 and PSEG2, each register field one less than its value
    constexpr uint32_t quanta() const {
        return 1 + ((bits_ & 7) + 1) + (((bits_ >> 19) & 7) + 1) + (((bits_ >> 16) & 7) + 1);
    }

   private:
    uint32_t bits_;
};

namespace esr {
inline constexpr uint32_t kBit1Error = 0x8000;
inline constexpr uint32_t kBit0Error = 0x4000;
inline constexpr uint32_t kAckError = 0x2000;
inline constexpr uint32_t kCrcError = 0x1000;
inline constexpr uint32_t kFormError = 0x0800;
inline constexpr uint32_t kStuffError = 0x0400;
inline constexpr uint32_t kErrors = 0xFC00;  // the six above: cleared by a read
inline constexpr uint32_t kTxWarning = 0x0200;
inline constexpr uint32_t kRxWarning = 0x0100;
inline constexpr uint32_t kIdle = 0x0080;
inline constexpr uint32_t kTransmitting = 0x0040;  // TXRX
inline constexpr uint32_t kErrorPassive = 0x0010;  // FLTCONF
inline constexpr uint32_t kBusOff = 0x0030;        // FLTCONF: 1x in the manual, reads 11
inline constexpr uint32_t kBusOffInterrupt = 0x0004;
inline constexpr uint32_t kErrorInterrupt = 0x0002;
inline constexpr uint32_t kWakeInterrupt = 0x0001;
inline constexpr uint32_t kInterrupts = kBusOffInterrupt | kErrorInterrupt | kWakeInterrupt;  // write 1 to clear
}  // namespace esr

// A message buffer's CODE (RM tables 22-5 and 22-6). The odd ones are BUSY, which only the module sets.
enum class Code : uint8_t {
    RxInactive = 0x0,
    RxFull = 0x2,
    RxEmpty = 0x4,
    RxOverrun = 0x6,
    TxInactive = 0x8,
    TxAnswer = 0xA,  // answers a remote frame with the buffer's data
    TxOnce = 0xC,
    TxAnswerPending = 0xE,  // a remote frame matched, or the CPU wrote it: sent once, then TxAnswer again
};

}  // namespace sim::peripherals::flexcan
