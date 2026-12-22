// The core's state, and the part of the machine the engines and generated code share with it: one block of memory, so
// that translated code reaches all of it from one base register.
//
// The AVR's registers, I/O registers and SRAM are one data space, and they are one array here: `data[0..31]` are r0-r31,
// `data[0x5D..0x5E]` is SP and `data[0x5F]` is SREG. A register window is not a call unless it has to be. Each I/O
// address says how it is read and written:
//
//   Plain    the byte in `data` is the register: its device keeps it current (at its events, not when it is read)
//   Device   the access goes to the device
//   Gated    (writes) the device's if it changes a bit that is set in `write_gate[address]`, else plain: a register
//            whose write usually has no effect now, such as an interrupt mask while no flag is up
//   Sreg     (writes) SREG: setting I holds interrupts off for one more instruction
//
// SBI and CBI on a port have a shortcut of their own, `quiet_bits`: most only move a pin nothing listens to.
//
// All of this is the same for every engine, so what the JIT may do inline is decided by the devices and not by the JIT.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "avr/isa.h"

namespace sim::avr {

inline constexpr uint16_t kSpl = 0x5D;
inline constexpr uint16_t kSph = 0x5E;
inline constexpr uint16_t kSreg = 0x5F;
inline constexpr uint16_t kSramBase = 0x0100;
inline constexpr size_t kFlashWords = 0x4000;  // 32 KB, the largest part modelled
inline constexpr uint16_t kPcMask = kFlashWords - 1;

enum class Access : uint8_t { Plain, Device, Gated, Sreg };

struct CpuState {
    std::array<uint8_t, 0x10000> data{};
    // CPU cycles since power-on: the only clock (a sleeping CPU's cycles count too)
    uint64_t cycles = 0;
    uint64_t wdr_at = 0;  // the cycle of the last WDR
    uint32_t pc = 0;      // in words
    // SEI (or a write that sets I) and RETI hold interrupts off for one more instruction
    bool irq_inhibit = false;
    // a breakpoint at this pc is passed once (resuming from a stop at it)
    int32_t skip_watch_pc = -1;

    uint16_t word(size_t low) const {
        return uint16_t(data[low] | (data[low + 1] << 8));
    }
    void set_word(size_t low, uint16_t value) {
        data[low] = uint8_t(value);
        data[low + 1] = uint8_t(value >> 8);
    }
    uint16_t sp() const {
        return word(kSpl);
    }
    bool flag(uint8_t mask) const {
        return (data[kSreg] & mask) != 0;
    }
};

struct Core {
    CpuState s;

    // ---- the bus
    std::array<Access, 0x100> read_access{};
    std::array<Access, 0x100> write_access{};
    std::array<uint8_t, 0x100> write_gate{};
    // [0]: CBI, [1]: SBI. A bit set here says that writing that bit of a port's PORT register does no more than write
    // it there and in PIN, two addresses below. The device may be spared the call; it is not told.
    std::array<std::array<uint8_t, 0x100>, 2> quiet_bits{};
    uint32_t sram_size = 0x0800;  // from kSramBase
    uint32_t irq_lines = 0;       // bit n: vector n's source is asserted and enabled
    uint64_t limit = 0;           // run until s.cycles reaches it; lowered when an event moves earlier
    std::array<uint16_t, kFlashWords> flash{};

    // ---- generated code (avr/jit.h)
    struct Jit {
        uint64_t entry_limit = 0;  // `limit` when native code was entered: s.cycles = entry_limit - its budget
        void* env = nullptr;       // the helpers' environment
        // a device's registers; what they return is avr/jit.h's
        uint32_t (*read)(Core* core, uint32_t address) = nullptr;
        uint32_t (*write)(Core* core, uint32_t address, uint32_t value) = nullptr;
        uint32_t (*write_bit)(Core* core, uint32_t address, uint32_t bit, uint32_t set) = nullptr;
        void* link = nullptr;      // the exit native code left by, if it could be linked
        bool bailed = false;       // it left in front of an instruction the interpreter must run
        // by tier (avr/jit.h) and pc: the trace that starts there, or the way out
        std::array<std::array<void*, kFlashWords>, 2> entry{};
        std::array<uint8_t, 0x10000> flags{};    // LAHF:SETO as a 16-bit value -> SREG's arithmetic bits
    } jit;

    bool sram(uint16_t address) const {
        return uint32_t(address) - kSramBase < sram_size;
    }
    // Pending and enabled, whatever I says: the lowest vector wins.
    bool irq_ready() const {
        return irq_lines != 0 && s.flag(sreg::kI);
    }
};

static_assert(offsetof(Core, s) == 0 && offsetof(CpuState, data) == 0);

// Why the core returned. A stop is a value, never an exception.
enum class StopKind : uint8_t {
    None,     // (internal: the instruction completed)
    Limit,    // the cycle limit was reached
    Sleep,    // SLEEP executed (pc is past it)
    Illegal,  // an encoding the part does not define (pc at it)
    Watch,    // a watched pc was reached (pc at it, not executed)
    Break,    // a data watch fired: stopped after the instruction
    Exit,     // the run was asked to end
};

struct Stop {
    StopKind kind = StopKind::None;
    uint16_t pc = 0;  // words
};

}  // namespace sim::avr
