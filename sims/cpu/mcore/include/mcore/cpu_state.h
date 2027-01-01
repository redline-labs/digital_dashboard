// The M·CORE's registers, the bits of its PSR and the numbers of its exceptions, and how an exception changes the PSR.
//
// What is said to be measured was measured on a unit's SC560002 (an M340): the reference manual of the core is not at
// hand, and the MMC2107's data sheet and Freescale's application note AN2220 leave it open.
#pragma once

#include <array>
#include <cstdint>
#include <utility>

#include "mcore/isa.h"

namespace sim::mcore {

namespace psr {
inline constexpr uint32_t kC = 1u << 0;    // the condition bit
inline constexpr uint32_t kAf = 1u << 1;   // the alternate register file is the one in use
inline constexpr uint32_t kFe = 1u << 4;   // fast interrupts enabled
inline constexpr uint32_t kIe = 1u << 6;   // interrupts enabled
inline constexpr uint32_t kEe = 1u << 8;   // exceptions enabled: while it is clear an error is unrecoverable
inline constexpr uint32_t kMm = 1u << 9;   // misaligned accesses allowed
// A trace exception is to come before the next instruction: an rte or rfi can set it, mtcr cannot (measured)
inline constexpr uint32_t kTp = 1u << 13;
// The trace mode: 1 every instruction, 3 those that change the flow, 2 nothing (measured)
inline constexpr unsigned kTraceShift = 14;
inline constexpr uint32_t kTm = 3u << kTraceShift;
inline constexpr unsigned kVectorShift = 16;  // the exception that is being handled, 7 bits
inline constexpr uint32_t kVectorMask = 0x7Fu << kVectorShift;
inline constexpr uint32_t kS = 1u << 31;  // the supervisor mode
// What mtcr, rte and rfi can write; the others read 0 (measured)
inline constexpr uint32_t kWritable = 0xBF7FD7D3;
// Two bits without a name that an exception clears besides those one expects (measured)
inline constexpr uint32_t kClearedOnEntry = (1u << 10) | (1u << 12);
}  // namespace psr

// An exception's entry is at VBR + 4 * n: the handler's address, and in bit 0 whether it uses the alternate registers.
namespace vector {
inline constexpr uint32_t kReset = 0;
inline constexpr uint32_t kMisaligned = 1;
inline constexpr uint32_t kAccessError = 2;
inline constexpr uint32_t kDivideByZero = 3;
inline constexpr uint32_t kIllegal = 4;
inline constexpr uint32_t kPrivilege = 5;
inline constexpr uint32_t kTrace = 6;
inline constexpr uint32_t kBreakpoint = 7;
inline constexpr uint32_t kUnrecoverable = 8;  // an error while PSR.EE is clear
inline constexpr uint32_t kInterrupt = 10;
inline constexpr uint32_t kFastInterrupt = 11;
inline constexpr uint32_t kAccelerator = 12;  // a word for an accelerator that is not there (measured)
inline constexpr uint32_t kNoRegionFetch = 14;  // no region of the MPU has the address (measured)
inline constexpr uint32_t kNoRegionData = 15;
inline constexpr uint32_t kTrap0 = 16;  // trap n: 16 + n
inline constexpr uint32_t kSystemCall = kTrap0 + 1;
inline constexpr uint32_t kFirstExternal = 32;  // the interrupt controller's, by level
inline constexpr uint32_t kEndExternal = 96;
}  // namespace vector

// The enables that psrset and psrclr name, by their bits: IE, FE, EE.
constexpr uint32_t psr_enables(uint32_t flags) {
    return ((flags & 1) != 0 ? psr::kIe : 0) | ((flags & 2) != 0 ? psr::kFe : 0) | ((flags & 4) != 0 ? psr::kEe : 0);
}

// The PSR a handler starts with. `entry` is what the vector table has for it.
constexpr uint32_t psr_on_entry(uint32_t before, uint32_t number, bool fast, uint32_t entry) {
    uint32_t v = before & ~(psr::kEe | psr::kIe | psr::kTm | psr::kClearedOnEntry | psr::kVectorMask | psr::kAf);
    if (fast) {
        v &= ~psr::kFe;
    }
    return v | psr::kS | ((number << psr::kVectorShift) & psr::kVectorMask) | ((entry & 1) != 0 ? psr::kAf : 0);
}

static_assert(psr_on_entry(~0u, vector::kUnrecoverable, false, 0) ==
              (~(psr::kEe | psr::kIe | psr::kTm | psr::kClearedOnEntry | psr::kVectorMask | psr::kAf) | (8u << 16)));
static_assert(psr_on_entry(psr::kFe, vector::kFastInterrupt, true, 1) == (psr::kS | (11u << 16) | psr::kAf));

struct CpuState {
    std::array<uint32_t, kRegisters> r{};  // those in use
    std::array<uint32_t, kRegisters> alternate{};  // the other file
    uint32_t c = 0;    // the condition bit
    uint32_t af = 0;   // whether `r` is the alternate file
    uint32_t psr = 0;  // all of PSR but C and AF
    std::array<uint32_t, control::kCount> cr{};
    uint32_t pc = 0;      // when it does not run
    uint64_t cycles = 0;  // it has taken so far

    constexpr void select_file(bool alternate_one) {
        if (alternate_one != (af != 0)) {
            std::swap(r, alternate);
            af = alternate_one ? 1 : 0;
        }
    }
    constexpr uint32_t read_psr() const {
        return (psr & ~(psr::kC | psr::kAf)) | (af != 0 ? psr::kAf : 0) | c;
    }
    constexpr void write_psr(uint32_t v) {
        psr = v;
        c = v & psr::kC;
        select_file((v & psr::kAf) != 0);
    }
};

// Why the core returned to the machine, which knows what to do about it.
enum class StopKind : uint8_t {
    None,
    Halt,         // a br to itself
    Event,        // what the machine asked for itself (`detail`)
    Limit,        // the limit in cycles
    Unsupported,  // a word it does not have
    DivideByZero,
    Fetch,        // nothing to fetch at `value`
};
struct Stop {
    StopKind kind = StopKind::None;
    uint8_t detail = 0;
    uint16_t word = 0;   // the instruction
    uint32_t pc = 0;     // where
    uint32_t value = 0;

    constexpr explicit operator bool() const { return kind != StopKind::None; }
};

}  // namespace sim::mcore
