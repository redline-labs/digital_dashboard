// The Cortex-A9's programmer-visible state: the registers in every mode, the CPSR, the CP15 system registers the
// firmware here touches, the VFP/NEON register file, and the result of a run of the core.
//
// The core is ARMv7-A as the Zynq-7000 carries it: ARM and Thumb-2, the Security Extensions (the part boots Secure and
// nothing here leaves it, so the Non-secure banks are not modelled), the short-descriptor MMU (the A9 has no LPAE),
// VFPv3-D32 with half-precision conversions, and Advanced SIMD. It has no hardware divide and no fused multiply-add:
// those encodings are UNDEFINED, as they are on the part.
//
// Bit masks are written as values (kCpsrI = 0x80).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace sim::armv7 {

// ---------------------------------------------------------------------------------------------------- CPSR
inline constexpr uint32_t kCpsrN = 0x80000000;
inline constexpr uint32_t kCpsrZ = 0x40000000;
inline constexpr uint32_t kCpsrC = 0x20000000;
inline constexpr uint32_t kCpsrV = 0x10000000;
inline constexpr uint32_t kCpsrQ = 0x08000000;
inline constexpr uint32_t kCpsrNzcv = 0xF0000000;
inline constexpr uint32_t kCpsrGe = 0x000F0000;
inline constexpr uint32_t kCpsrE = 0x00000200;  // big-endian data (not modelled: setting it is a model gap)
inline constexpr uint32_t kCpsrA = 0x00000100;  // asynchronous abort masked
inline constexpr uint32_t kCpsrI = 0x00000080;  // IRQ masked
inline constexpr uint32_t kCpsrF = 0x00000040;  // FIQ masked
inline constexpr uint32_t kCpsrT = 0x00000020;  // Thumb
inline constexpr uint32_t kCpsrMode = 0x0000001F;
// ITSTATE lives in CPSR[15:10] (IT[7:2]) and CPSR[26:25] (IT[1:0]).
inline constexpr uint32_t kCpsrIt = 0x0600FC00;

enum class Mode : uint8_t {
    Usr = 0x10,
    Fiq = 0x11,
    Irq = 0x12,
    Svc = 0x13,
    Mon = 0x16,
    Abt = 0x17,
    Und = 0x1B,
    Sys = 0x1F,
};

// True for the mode encodings the part implements (anything else is UNPREDICTABLE; the core refuses the change).
constexpr bool valid_mode(uint32_t m) {
    switch (m) {
        case 0x10: case 0x11: case 0x12: case 0x13: case 0x16: case 0x17: case 0x1B: case 0x1F:
            return true;
        default:
            return false;
    }
}

// The register banks: User/System share one; each exception mode has its own SP, LR and SPSR, and FIQ its own r8-r12.
enum class Bank : uint8_t { Usr, Fiq, Irq, Svc, Mon, Abt, Und, Count_ };

constexpr Bank bank_of(uint32_t mode) {
    switch (mode & kCpsrMode) {
        case 0x11: return Bank::Fiq;
        case 0x12: return Bank::Irq;
        case 0x13: return Bank::Svc;
        case 0x16: return Bank::Mon;
        case 0x17: return Bank::Abt;
        case 0x1B: return Bank::Und;
        default: return Bank::Usr;
    }
}

// ---------------------------------------------------------------------------------------------------- CP15
inline constexpr uint32_t kSctlrM = 0x00000001;    // MMU on
inline constexpr uint32_t kSctlrA = 0x00000002;    // alignment checking
inline constexpr uint32_t kSctlrC = 0x00000004;
inline constexpr uint32_t kSctlrZ = 0x00000800;
inline constexpr uint32_t kSctlrI = 0x00001000;
inline constexpr uint32_t kSctlrV = 0x00002000;    // high vectors (0xFFFF0000)
inline constexpr uint32_t kSctlrAfe = 0x20000000;  // access flag enable (AP[0] is the access flag)
inline constexpr uint32_t kSctlrTre = 0x10000000;  // TEX remap
inline constexpr uint32_t kSctlrTe = 0x40000000;   // exceptions taken in Thumb
inline constexpr uint32_t kSctlrEe = 0x02000000;   // exceptions taken big-endian (not modelled)
// What the A9 reads after reset (TRM 4.3.9): the RES1 bits, Z clear, everything else off.
inline constexpr uint32_t kSctlrReset = 0x00C50078;

// Identification (Cortex-A9 r3p0, as the Zynq-7000 carries it).
inline constexpr uint32_t kMidr = 0x413FC090;
inline constexpr uint32_t kCtr = 0x83338003;
inline constexpr uint32_t kClidr = 0x09200003;    // L1 I and D; LoC 1, LoUIS 1 (the L2 is the PL310, outside)
inline constexpr uint32_t kCcsidrData = 0xE01FE019;  // 32 KB, 4 ways, 32-byte lines (256 sets)
inline constexpr uint32_t kCcsidrInsn = 0x201FE019;
inline constexpr uint32_t kFpsid = 0x41033094;
inline constexpr uint32_t kMvfr0 = 0x10110222;
inline constexpr uint32_t kMvfr1 = 0x01111111;

// FPSCR / FPEXC
inline constexpr uint32_t kFpscrNzcv = 0xF0000000;
inline constexpr uint32_t kFpscrQc = 0x08000000;
inline constexpr uint32_t kFpscrAhp = 0x04000000;
inline constexpr uint32_t kFpscrDn = 0x02000000;
inline constexpr uint32_t kFpscrFz = 0x01000000;
inline constexpr uint32_t kFpscrRmode = 0x00C00000;
inline constexpr uint32_t kFpscrIdc = 0x80, kFpscrIxc = 0x10, kFpscrUfc = 0x08, kFpscrOfc = 0x04, kFpscrDzc = 0x02,
                          kFpscrIoc = 0x01;
// What a write keeps: the A9 traps no exceptions, so the enable bits (IDE..IOE) and LEN/STRIDE read as zero.
inline constexpr uint32_t kFpscrWritable = 0xFFC0009F;
inline constexpr uint32_t kFpexcEn = 0x40000000;

struct Cp15 {
    uint32_t sctlr = kSctlrReset;
    uint32_t actlr = 0;
    uint32_t cpacr = 0;
    uint32_t scr = 0;
    uint32_t nsacr = 0;
    uint32_t ttbr0 = 0;
    uint32_t ttbr1 = 0;
    uint32_t ttbcr = 0;
    uint32_t dacr = 0;
    uint32_t dfsr = 0;
    uint32_t ifsr = 0;
    uint32_t adfsr = 0;
    uint32_t aifsr = 0;
    uint32_t dfar = 0;
    uint32_t ifar = 0;
    uint32_t par = 0;
    uint32_t prrr = 0x00098AA4;
    uint32_t nmrr = 0x44E048E0;
    uint32_t contextidr = 0;
    uint32_t tpidrurw = 0;
    uint32_t tpidruro = 0;
    uint32_t tpidrprw = 0;
    uint32_t vbar = 0;
    uint32_t mvbar = 0;
    uint32_t csselr = 0;
    uint32_t diag = 0;      // the A9's diagnostic control register (c15, 0, c0, 1)
    uint32_t power = 0;     // power control (c15, 0, c0, 0)
    uint32_t tlb_lockdown = 0;
};

// ---------------------------------------------------------------------------------------------------- state
struct CpuState {
    // r0-r14 as the current mode sees them; r[15] is unused (the pc is `pc`).
    std::array<uint32_t, 16> r{};
    uint32_t pc = 0;
    uint32_t cpsr = 0x1D3;  // SVC, A I F masked, ARM

    // The banked copies of the registers not currently in r[]: r13/r14 of each bank, r8-r12 for User and FIQ, and
    // each exception mode's SPSR. switch_mode() moves them.
    std::array<std::array<uint32_t, 2>, size_t(Bank::Count_)> banked_sp_lr{};
    std::array<uint32_t, 5> usr_r8_12{};
    std::array<uint32_t, 5> fiq_r8_12{};
    std::array<uint32_t, size_t(Bank::Count_)> spsr{};

    Cp15 cp15;
    uint32_t mpidr = 0x80000000;  // bit 31 set (the multiprocessor format); the low byte is the CPU number
    uint32_t cbar = 0xF8F00000;   // where the SCU and the private peripherals are

    // VFP / NEON: D0-D31 (S0-S31 alias D0-D15; Q0-Q15 pair them).
    std::array<uint64_t, 32> d{};
    uint32_t fpscr = 0;
    uint32_t fpexc = 0;

    // The local exclusive monitor (LDREX/STREX). The global one, which the other core's stores clear, is the
    // machine's.
    bool exclusive = false;
    uint32_t exclusive_addr = 0;
    // The event register WFE waits on (SEV from any core, an exception return, the monitor clearing).
    bool event = false;

    // Core cycles since reset (one per instruction).
    uint64_t cycles = 0;
    // Instructions executed by the interpreter and the block engine, and the JIT's helper steps.
    uint64_t instructions = 0;

    // A breakpoint at this pc is passed once (the resume of a stop at a breakpoint).
    int64_t skip_watch_pc = -1;

    uint32_t mode() const {
        return cpsr & kCpsrMode;
    }
    bool thumb() const {
        return (cpsr & kCpsrT) != 0;
    }
    bool privileged() const {
        return mode() != uint32_t(Mode::Usr);
    }
    bool has_spsr() const {
        const uint32_t m = mode();
        return m != uint32_t(Mode::Usr) && m != uint32_t(Mode::Sys);
    }
    uint32_t& current_spsr() {
        return spsr[size_t(bank_of(mode()))];
    }

    uint32_t itstate() const {
        return ((cpsr >> 8) & 0xFC) | ((cpsr >> 25) & 0x3);
    }
    void set_itstate(uint32_t it) {
        cpsr = (cpsr & ~kCpsrIt) | ((it & 0xFC) << 8) | ((it & 0x3) << 25);
    }
    bool in_it_block() const {
        return (itstate() & 0xF) != 0;
    }

    // S<n> (n < 32): the low or high half of D<n/2>.
    uint32_t s(unsigned n) const {
        return uint32_t(d[n >> 1] >> (32 * (n & 1)));
    }
    void set_s(unsigned n, uint32_t v) {
        const unsigned shift = 32 * (n & 1);
        d[n >> 1] = (d[n >> 1] & ~(uint64_t(0xFFFFFFFF) << shift)) | (uint64_t(v) << shift);
    }
};

// Moves the banked registers so `r` is the view of mode `to`; the CPSR's mode field is the caller's.
inline void switch_bank(CpuState& s, uint32_t from, uint32_t to) {
    const Bank a = bank_of(from);
    const Bank b = bank_of(to);
    if (a == b) {
        return;
    }
    s.banked_sp_lr[size_t(a)] = {s.r[13], s.r[14]};
    if (a == Bank::Fiq) {
        for (size_t i = 0; i < 5; ++i) {
            s.fiq_r8_12[i] = s.r[8 + i];
            s.r[8 + i] = s.usr_r8_12[i];
        }
    } else if (b == Bank::Fiq) {
        for (size_t i = 0; i < 5; ++i) {
            s.usr_r8_12[i] = s.r[8 + i];
            s.r[8 + i] = s.fiq_r8_12[i];
        }
    }
    s.r[13] = s.banked_sp_lr[size_t(b)][0];
    s.r[14] = s.banked_sp_lr[size_t(b)][1];
}

// The User-mode copy of r8-r14, whatever the current mode (LDM/STM with ^, and the debugger).
inline uint32_t user_reg(const CpuState& s, unsigned n) {
    const Bank cur = bank_of(s.mode());
    if (n >= 8 && n <= 12 && cur == Bank::Fiq) {
        return s.usr_r8_12[n - 8];
    }
    if ((n == 13 || n == 14) && cur != Bank::Usr) {
        return s.banked_sp_lr[size_t(Bank::Usr)][n - 13];
    }
    return s.r[n];
}
inline void set_user_reg(CpuState& s, unsigned n, uint32_t v) {
    const Bank cur = bank_of(s.mode());
    if (n >= 8 && n <= 12 && cur == Bank::Fiq) {
        s.usr_r8_12[n - 8] = v;
    } else if ((n == 13 || n == 14) && cur != Bank::Usr) {
        s.banked_sp_lr[size_t(Bank::Usr)][n - 13] = v;
    } else {
        s.r[n] = v;
    }
}

// The exception vectors, as offsets from VBAR (or 0xFFFF0000 with SCTLR.V).
enum class Vector : uint8_t {
    Reset = 0x00,
    Undefined = 0x04,
    Svc = 0x08,
    PrefetchAbort = 0x0C,
    DataAbort = 0x10,
    Irq = 0x18,
    Fiq = 0x1C,
};

// Why the core returned. A stop is a value, never an exception.
enum class StopKind : uint8_t {
    None,   // (internal: the instruction completed)
    Limit,  // the cycle limit was reached (the quantum ended)
    Wait,   // WFI, or WFE with no event: the core sleeps until it is woken (pc is past it)
    Watch,  // a watched pc was reached (pc at it, not executed)
    Break,  // a data watch fired, a vector was caught or a break was requested: the run stopped after the instruction
    Exit,   // request_exit(): the run was asked to end
    Yield,  // the core asked to let the other run (a failed STREX, SEV): the machine's interleave, not a stop
};

struct Stop {
    StopKind kind = StopKind::None;
    uint32_t pc = 0;
    uint32_t detail = 0;
};

}  // namespace sim::armv7
