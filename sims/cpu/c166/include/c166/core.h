// The core's state, and the part of the machine the engines and generated code share with it: one block of memory, so
// that translated code reaches all of it from one base register.
//
// The active register bank is `s.r`. The global bank is also memory, at CP; while it is the active one, `s.r` is where
// it lives and an access through memory is sent there. The page it lies in is therefore never mapped directly.
//
// Memory is reached through a table of 512-byte pages: a page that is plain RAM or flash has a host pointer, and
// everything else (registers, the register bank, nothing at all) is null and goes through the machine. `near` is for
// the 16-bit addresses of the current data page pointers: there the pointer is to where address 0 would be, so that
// the whole address is added to it.
//
// A register in the I/O space says how it is read and written:
//
//   Plain    the word in `io` is the register: its device keeps it current
//   Device   the access goes to the device
//   Core     (E)SFRs that are CPU state: kept in `s`, not in `io`
//   Ic       (writes) an interrupt control register: the machine arbitrates again
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "c166/isa.h"
#include "common/run.h"
#include "common/soc_map.h"

namespace sim::c166 {

inline constexpr uint32_t kFlashBase = 0xC0'0000;
inline constexpr uint32_t kFlashSize = 0x5'0000;  // C0'0000 to C4'FFFF
inline constexpr uint32_t kCodeWords = kFlashSize / 2;
inline constexpr uint32_t kPageShift = 9;
inline constexpr uint32_t kPages = 0x100'0000u >> kPageShift;
inline constexpr uint32_t kNearPages = 0x1'0000u >> kPageShift;
inline constexpr uint32_t kLxSegment = 0x20;  // the segment the big peripherals are in

// (E)SFRs that are the CPU's own.
namespace sfr {
inline constexpr uint16_t kDpp0 = 0xFE00, kDpp3 = 0xFE06, kCsp = 0xFE08, kMdh = 0xFE0C, kMdl = 0xFE0E, kCp = 0xFE10,
                          kSp = 0xFE12, kStkov = 0xFE14, kStkun = 0xFE16, kCpucon1 = 0xFE18, kCpucon2 = 0xFE1A,
                          kPecc0 = 0xFEC0, kSpseg = 0xFF0C, kMdc = 0xFF0E, kPsw = 0xFF10, kVecseg = 0xFF12,
                          kZeros = 0xFF1C, kOnes = 0xFF1E, kTfr = 0xFFAC, kPecisnc = 0xFFD8;
}  // namespace sfr

enum class Access : uint8_t { Unclaimed, Plain, Device, Core, Ic };
using RegisterRange = common::RegisterRange<Access>;

// The registers the machine itself has on every part: the CPU's own, and the interrupt controller's, which are storage
// looked at when a request is served.
inline constexpr uint16_t kBnksel0 = 0xEC20, kSrcp0 = 0xEC40, kPecseg0 = 0xEC80;
inline constexpr auto kMachineRegisters = std::to_array<RegisterRange>({
    {sfr::kDpp0, sfr::kCsp, Access::Core, Access::Core},
    {sfr::kMdh, sfr::kCpucon2, Access::Core, Access::Core},
    {sfr::kSpseg, sfr::kVecseg, Access::Core, Access::Core},
    {sfr::kZeros, sfr::kOnes, Access::Core, Access::Core},
    {sfr::kTfr, sfr::kTfr, Access::Core, Access::Core},
    {sfr::kPecc0, sfr::kPecc0 + 14},
    {sfr::kPecisnc, sfr::kPecisnc},
    {kBnksel0, kBnksel0 + 6},
    {kSrcp0, kSrcp0 + 30},
    {kPecseg0, kPecseg0 + 14},
});

struct CpuState {
    std::array<uint16_t, 16> r{};  // the active bank
    uint16_t psw = 0;
    uint16_t sp = 0;
    uint16_t cp = 0;
    std::array<uint16_t, 4> dpp{};
    uint16_t mdl = 0;
    uint16_t mdh = 0;
    uint16_t mdc = 0;
    uint16_t stkov = 0;
    uint16_t stkun = 0;
    uint16_t spseg = 0;
    uint16_t vecseg = 0;
    uint16_t cpucon1 = 0;
    uint16_t cpucon2 = 0;
    uint16_t tfr = 0;
    std::array<std::array<uint16_t, 16>, 2> local{};  // local banks 1 and 2, while not active
    uint32_t pc = 0;                                  // CSP and IP
    // CPU cycles since power-on: the only clock (a sleeping CPU's cycles count too)
    uint64_t cycles = 0;
    // An ATOMIC or EXTend sequence: instructions left in it. Interrupts wait for its end.
    uint8_t ext_left = 0;
    bool ext_regs = false;
    ExtKind ext = ExtKind::None;
    uint16_t ext_value = 0;
    uint8_t trap = 0;  // a hardware trap to enter before the next instruction (its number), or 0
    // a breakpoint at this pc is passed once (resuming from a stop at it)
    int32_t skip_watch_pc = -1;

    unsigned bank() const {
        return (psw & psw::kBank) >> 8;
    }
    bool operator==(const CpuState&) const = default;
};

struct Core {
    CpuState s;

    uint64_t limit = 0;     // run until s.cycles reaches it; lowered when an event moves earlier
    uint8_t irq_level = 0;  // the ILVL of the request that won the arbitration, or 0
    uint8_t irq_node = 0;   // and its trap number
    bool irq_due = false;   // it is above the CPU's level and IEN is set

    std::array<uint8_t*, kNearPages> near_read{};
    std::array<uint8_t*, kNearPages> near_write{};
    // host pointer of the page's first byte, or null
    std::array<uint8_t*, kPages> page_read{};
    std::array<uint8_t*, kPages> page_write{};

    // Segment 0 (RAM and the register areas), then segment 20h.
    std::array<uint8_t, 0x20000> io{};
    std::array<uint8_t, 0x1000> psram{};
    std::array<uint8_t, kFlashSize> flash{};
    // by word of `io`
    std::array<Access, 0x10000> read_access{};
    std::array<Access, 0x10000> write_access{};

    uint16_t io_word(uint32_t offset) const {
        return uint16_t(io[offset] | (io[offset + 1] << 8));
    }
    void set_io_word(uint32_t offset, uint16_t value) {
        io[offset] = uint8_t(value);
        io[offset + 1] = uint8_t(value >> 8);
    }

    // ---- generated code (c166/jit.h)
    struct Jit {
        uint64_t entry_limit = 0;  // `limit` when native code was entered: s.cycles = entry_limit - its budget
        void* link = nullptr;      // the exit native code left by, if it could be linked
        bool bailed = false;       // it left in front of an instruction the interpreter must run
        void* env = nullptr;       // the machine
        // Accesses native code does not do itself, all at 24-bit addresses. A device's: the value, and whether to leave
        // (kLeave). One through a pointer that found no page: the value, or kRefused if it is not plain memory.
        uint32_t (*read)(Core*, uint32_t address) = nullptr;
        uint32_t (*write)(Core*, uint32_t address, uint32_t value, uint32_t size) = nullptr;
        uint32_t (*load)(Core*, uint32_t address, uint32_t size) = nullptr;
        uint32_t (*store)(Core*, uint32_t address, uint32_t value, uint32_t size) = nullptr;
        std::array<uint8_t, 0x200> flags{};  // PSW's N, C, V and Z by what LAHF gives (bits 0-7) and SETO (bit 8)
    } jit;
};

static_assert(offsetof(Core, s) == 0 && offsetof(CpuState, r) == 0);

// Where an address lies in `Core::io`: segment 0, or segment 20h past it.
constexpr bool in_io(uint32_t address) {
    return address < 0x1'0000 || (address >> 16) == kLxSegment;
}
constexpr uint32_t io_offset(uint32_t address) {
    return (address & 0xFFFF) | (address >= 0x1'0000 ? 0x1'0000u : 0u);
}

// the (E)SFR areas proper, where writing one byte clears the other
constexpr bool in_sfr_area(uint32_t address) {
    return address < 0x1'0000 && (address >= 0xFE00 || (address >= 0xF000 && address < 0xF200));
}

using common::Stop;
using common::StopKind;

}  // namespace sim::c166
