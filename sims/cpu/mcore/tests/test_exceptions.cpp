// The exceptions of the M·CORE as the machine takes them: the vector, the pc and PSR that are saved, the PSR in the
// handler, the way back, and what an instruction that took one has not done. The vectors and the PSR's bits are the
// architecture's. What is called measured was measured on a unit, where the manual is silent or not at hand.
#include <format>
#include <string>

#include "machine_cases.h"

using namespace sim::mcore;
using namespace sim::mcore::encode;
using namespace sim::mcore::test;

namespace {

constexpr uint32_t kTraceAll = 1u << 14;  // PSR.TM
constexpr uint32_t kTraceFlow = 3u << 14;
constexpr uint32_t kSup = psr::kS | psr::kEe;

constexpr uint32_t in_handler(uint32_t before, uint32_t number) {
    return psr_on_entry(before, number, false, 0);
}

}  // namespace

TEST(misaligned_access) {
    struct Case {
        const char* name;
        uint16_t word;
        uint32_t address;  // in r3
    };
    constexpr Case kCases[] = {
        {"ld at 2 mod 4", ld(2, 3, 0), kRam + 2},   {"ld at 1 mod 4", ld(2, 3, 4), kRam + 1},
        {"ldh at an odd address", ldh(2, 3, 0), kRam + 1}, {"st at 2 mod 4", st(2, 3, 0), kRam + 2},
        {"sth at an odd address", sth(2, 3, 2), kRam + 3}, {"ldq at 2 mod 4", ldq(3), kRam + 2},
        {"stq at 2 mod 4", stq(3), kRam + 2},
    };
    for (const Case& c : kCases) {
        Bench b;
        b.start({c.word}, kSup | psr::kC);
        b.r(2) = 0x1234;
        b.r(3) = c.address;
        b.r(4) = 0x44;
        mctest::check(b.run() == int(vector::kMisaligned), c.name);
        CHECK_EQ(b.epc(), kCode);
        CHECK_EQ(b.epsr(), kSup | psr::kC);
        CHECK_EQ(b.psr(), in_handler(kSup | psr::kC, vector::kMisaligned));
        CHECK_EQ(b.r(2), 0x1234u);
        CHECK_EQ(b.r(4), 0x44u);
        CHECK_EQ(b.machine.mem.read(kRam, 4), 0u);
        CHECK_EQ(b.machine.mem.read(kRam + 4, 4), 0u);
    }
    for (const uint16_t word : {ldm(12), stm(12)}) {
        Bench b;
        b.start({word}, kSup);
        b.r(0) = kRam + 2;
        b.r(12) = 0xC;
        CHECK_EQ(b.run(), int(vector::kMisaligned));
        CHECK_EQ(b.r(12), 0xCu);
        CHECK_EQ(b.machine.mem.read(kRam, 4), 0u);
    }
}

// With PSR.MM set the access is made at the address as it is. How the bytes lie is the model's choice.
TEST(misaligned_access_allowed) {
    Bench b;
    b.start({ld(2, 3, 0), st(4, 3, 4), br(4, 4)}, kSup | psr::kMm);
    b.r(3) = kRam + 2;
    b.r(4) = 0xABCD;
    b.machine.mem.write(kRam, 4, 0x1122'3344);
    b.machine.mem.write(kRam + 4, 4, 0x5566'7788);
    CHECK_EQ(b.run(), kNoException);
    CHECK_EQ(b.r(2), 0x3344'5566u);
    CHECK_EQ(b.machine.mem.read(kRam + 4, 4), 0x5566'0000u);
    CHECK_EQ(b.machine.mem.read(kRam + 8, 4), 0xABCD'0000u);
}

TEST(divide_by_zero) {
    for (const uint16_t word : {divu(2), divs(2)}) {
        Bench b;
        b.start({movi(4, 1), word}, kSup);
        b.r(1) = 0;
        b.r(2) = 100;
        CHECK_EQ(b.run(), int(vector::kDivideByZero));
        CHECK_EQ(b.epc(), kCode + 2);
        CHECK_EQ(b.psr(), in_handler(kSup, vector::kDivideByZero));
        CHECK_EQ(b.r(2), 100u);
    }
}

// Words of each kind that is not an instruction: measured.
TEST(illegal_instruction) {
    constexpr uint16_t kWords[] = {
        0x000E, 0x000F, 0x0010, 0x001F, 0x0800, 0x09FF,
        0x10D0, 0x11E5, 0x18D0, 0x19F2,  // mfcr and mtcr of cr13 to cr31
        0x2600, 0x27FF, 0x2C20, 0x2C70,  // bmaski 2 to 7
        0x3200, 0x3220, 0x3260,          // bgeni 0, 2 to 6
        0x4800, 0x4FFF, 0x5000, 0x5FFF, 0x6900, 0x6FFF,
    };
    for (const uint16_t word : kWords) {
        Bench b;
        b.start({movi(2, 1), word, movi(3, 1)}, kSup);
        mctest::check(b.run() == int(vector::kIllegal), std::format("{:04x}", word));
        CHECK_EQ(b.epc(), kCode + 2);
        CHECK_EQ(b.psr(), in_handler(kSup, vector::kIllegal));
        CHECK_EQ(b.r(3), 0u);
        CHECK_EQ(b.machine.records().illegal_count, 1u);
    }
}

// The manual has loopt, and the part does not (measured): whatever C is, and nothing of it is done.
TEST(loopt_is_illegal) {
    for (const Engine engine : kEngines) {
        for (const uint32_t c : {0u, 1u}) {
            Bench b(engine);
            b.start({movi(2, 1), loopt(3, 2, 0), movi(4, 1)}, kSup | c);
            b.r(3) = 5;
            CHECK_EQ(b.run(), int(vector::kIllegal));
            CHECK_EQ(b.epc(), kCode + 2);
            CHECK_EQ(b.r(3), 5u);
            CHECK_EQ(b.r(4), 0u);
        }
    }
}

// The words of the interface to an accelerator, with none there: measured.
TEST(accelerator_word) {
    for (const uint16_t word : {uint16_t{0x4000}, uint16_t{0x4123}, uint16_t{0x47FF}}) {
        Bench b;
        b.start({movi(2, 1), word, movi(3, 1)}, kSup);
        CHECK_EQ(b.run(), int(vector::kAccelerator));
        CHECK_EQ(b.epc(), kCode + 2);
        CHECK_EQ(b.r(3), 0u);
    }
    Bench disabled;
    disabled.start({uint16_t{0x4000}}, psr::kS);
    CHECK_EQ(disabled.run(), int(vector::kUnrecoverable));
}

// jmpi and jsri to an odd address take the exception there, with nothing traced. rte ignores bit 0, as jmp and jsr do.
// Measured.
TEST(odd_pc) {
    Bench jump;
    jump.start({jmpi(kCode, kCode + 4), 0, 0x0000, 0x4101}, kSup | kTraceAll);
    CHECK_EQ(jump.run(), int(vector::kMisaligned));
    CHECK_EQ(jump.epc(), 0x4101u);
    CHECK_EQ(jump.machine.records().trace_count, 0u);

    Bench back;
    back.start({mtcr(2, control::kEpc), mtcr(3, control::kEpsr), rte(), movi(4, 1), trap(0)}, kSup);
    back.r(2) = kCode + 9;
    back.r(3) = kSup;
    CHECK_EQ(back.run(), int(vector::kTrap0));
    CHECK_EQ(back.epc(), kCode + 8);
    CHECK_EQ(back.r(4), 0u);
}

TEST(privilege_violation) {
    constexpr uint32_t kUser = psr::kEe | psr::kIe;
    for (const uint16_t word : {mfcr(2, 1), mtcr(2, 11), psrset(kIe), psrclr(kEe), psrset(kAf), rte(), rfi(), stop(),
                                wait(), doze()}) {
        Bench b;
        b.start({word, movi(3, 1)}, kUser);
        b.r(2) = 0x77;
        b.machine.cpu.cr[11] = 0x11;
        mctest::check(b.run() == int(vector::kPrivilege), std::format("{:04x}", word));
        CHECK_EQ(b.epc(), kCode);
        CHECK_EQ(b.epsr(), kUser);
        CHECK_EQ(b.psr(), in_handler(kUser, vector::kPrivilege));
        CHECK_EQ(b.r(2), 0x77u);
        CHECK_EQ(b.r(3), 0u);
        CHECK_EQ(b.machine.cpu.cr[11], 0x11u);
        CHECK_EQ(b.machine.records().privilege_violations.at(kCode), 1u);
    }
    Bench allowed;
    allowed.start({movi(2, 3), mvc(4), encode::sync(), idly4(), trap(2)}, psr::kEe);
    CHECK_EQ(allowed.run(), int(vector::kTrap0) + 2);
    CHECK_EQ(allowed.epc(), kCode + 8);
}

// They save their own address: the handler steps over them.
TEST(trap_and_bkpt) {
    constexpr uint32_t kPsr = kSup | psr::kIe | psr::kFe | psr::kC;
    for (unsigned n = 0; n < 4; ++n) {
        Bench b;
        b.start({movi(2, 1), trap(n)}, kPsr);
        CHECK_EQ(b.run(), int(vector::kTrap0 + n));
        CHECK_EQ(b.epc(), kCode + 2);
        CHECK_EQ(b.epsr(), kPsr);
        CHECK_EQ(b.psr(), in_handler(kPsr, vector::kTrap0 + n));
    }
    Bench b;
    b.start({movi(2, 1), bkpt()}, psr::kEe);
    CHECK_EQ(b.run(), int(vector::kBreakpoint));
    CHECK_EQ(b.epc(), kCode + 2);
}

// With PSR.EE clear each of them is the unrecoverable error: measured for the traps, bkpt and an accelerator's word.
TEST(unrecoverable_error) {
    struct Case {
        uint16_t word;
        uint32_t psr;
    };
    for (const Case& c : {Case{ld(2, 3, 0), psr::kS}, Case{divu(2), psr::kS}, Case{0x0010, psr::kS},
                          Case{mfcr(2, 0), 0}, Case{trap(0), psr::kS}, Case{trap(1), psr::kS}, Case{bkpt(), psr::kS}}) {
        Bench b;
        b.start({c.word}, c.psr);
        b.r(1) = 0;
        b.r(3) = kRam + 2;
        mctest::check(b.run() == int(vector::kUnrecoverable), std::format("{:04x}", c.word));
        CHECK_EQ(b.epc(), kCode);
        CHECK_EQ(b.psr(), in_handler(c.psr, vector::kUnrecoverable));
    }
}

TEST(fetch_from_nowhere) {
    for (const uint32_t target : {0x20'0000u, kRam + kRamSize, 0x20'0001u}) {
        Bench b;
        b.start({jmp(3)}, kSup);
        b.r(3) = target;
        CHECK_EQ(b.run(), int(vector::kAccessError));
        CHECK_EQ(b.epc(), target & ~1u);
        CHECK_EQ(b.psr(), in_handler(kSup, vector::kAccessError));
    }
    // From the core's own space the bus never ends it: no exception, and no instruction any more. Measured.
    Bench hung;
    hung.start({jmp(3)}, kSup);
    hung.r(3) = 0xFFFF'FFFF;
    CHECK_EQ(hung.run(), kNoException);
    CHECK(hung.machine.bus_hung());
    CHECK_EQ(hung.machine.cpu.pc, 0xFFFF'FFFEu);
}

// TM 01 traces every instruction and 11 those that can change the flow, taken or not; 10 traces nothing. The exception
// comes after the instruction, and returns to the next. Measured.
TEST(trace_modes) {
    Bench all;
    all.start({movi(2, 1), movi(3, 1)}, kSup | kTraceAll);
    CHECK_EQ(all.run(), int(vector::kTrace));
    CHECK_EQ(all.epc(), kCode + 2);
    CHECK_EQ(all.r(2), 1u);
    CHECK_EQ(all.r(3), 0u);
    CHECK_EQ(all.epsr(), kSup | kTraceAll);
    CHECK_EQ(all.psr(), in_handler(kSup | kTraceAll, vector::kTrace));
    CHECK_EQ(all.machine.records().trace_count, 1u);

    Bench taken;
    taken.start({movi(2, 1), br(2, 8), 0, 0, movi(3, 1)}, kSup | kTraceFlow);
    CHECK_EQ(taken.run(), int(vector::kTrace));
    CHECK_EQ(taken.epc(), kCode + 8);
    CHECK_EQ(taken.r(2), 1u);
    CHECK_EQ(taken.r(3), 0u);

    Bench not_taken;
    not_taken.start({bt(0, 8), movi(3, 1)}, kSup | kTraceFlow);
    CHECK_EQ(not_taken.run(), int(vector::kTrace));
    CHECK_EQ(not_taken.epc(), kCode + 2);

    Bench none;
    none.start({movi(2, 1), br(2, 8), 0, 0, br(8, 8)}, kSup | (2u << 14));
    CHECK_EQ(none.run(), kNoException);
    CHECK_EQ(none.machine.records().trace_count, 0u);
}

// What is traced goes by the mode an instruction begins with, but for rte, which is traced by the PSR it restores. One
// that takes an exception itself is not traced. Measured.
TEST(trace_of_what_changes_the_mode) {
    Bench clears;
    clears.start({mtcr(2, control::kPsr), movi(3, 1)}, kSup | kTraceAll);
    clears.r(2) = kSup;
    CHECK_EQ(clears.run(), int(vector::kTrace));
    CHECK_EQ(clears.epc(), kCode + 2);
    CHECK_EQ(clears.r(3), 0u);
    CHECK_EQ(clears.machine.records().trace_count, 1u);

    Bench back;
    back.start({rte(), movi(4, 1), movi(5, 1), br(6, 6)}, kSup | kTraceAll);
    back.machine.cpu.cr[control::kEpc] = kCode + 4;
    back.machine.cpu.cr[control::kEpsr] = kSup;
    CHECK_EQ(back.run(), kNoException);
    CHECK_EQ(back.machine.records().trace_count, 0u);
    CHECK_EQ(back.r(4), 0u);
    CHECK_EQ(back.r(5), 1u);

    Bench own;
    own.start({trap(0)}, kSup | kTraceAll);
    CHECK_EQ(own.run(), int(vector::kTrap0));
    CHECK_EQ(own.machine.records().trace_count, 0u);

    // PSR.TP restored: a trace is due before anything else, and the bit is not kept.
    Bench due;
    due.start({mtcr(2, control::kEpc), mtcr(3, control::kEpsr), rte(), movi(4, 1)}, kSup);
    due.r(2) = kCode + 6;
    due.r(3) = kSup | psr::kTp;
    CHECK_EQ(due.run(), int(vector::kTrace));
    CHECK_EQ(due.epc(), kCode + 6);
    CHECK_EQ(due.epsr(), kSup);
    CHECK_EQ(due.r(4), 0u);
}

TEST(vector_base) {
    Bench b;
    b.start({trap(0)}, kSup);
    b.machine.cpu.cr[control::kVbr] = kOtherTable;
    CHECK_EQ(b.run(), int(vector::kTrap0));
    CHECK_EQ(b.machine.cpu.pc, kOtherHandlers + kHandlerSize * vector::kTrap0);
}

// Bit 0 of a vector's entry has its handler run on the alternate registers.
TEST(handler_on_the_alternate_registers) {
    Bench b;
    b.put32(4 * vector::kSystemCall, 0x2401);
    b.put(0x2400, {mov(5, 6), mfcr(7, control::kEpc), addi(7, 2), mtcr(7, control::kEpc), rte()});
    b.start({trap(1), mov(8, 9), br(4, 4)}, kSup | psr::kC);
    for (uint32_t n = 0; n < kRegisters; ++n) {
        b.r(n) = 0x100 + n;
        b.machine.cpu.alternate[n] = 0x200 + n;
    }
    CHECK_EQ(b.run(), kNoException);
    CHECK_EQ(b.machine.cpu.pc, kCode + 4);
    CHECK_EQ(b.psr(), kSup | psr::kC);
    CHECK_EQ(b.machine.cpu.alternate[5], 0x206u);
    CHECK_EQ(b.machine.cpu.alternate[7], kCode + 2);
    CHECK_EQ(b.r(5), 0x105u);
    CHECK_EQ(b.r(7), 0x107u);
    CHECK_EQ(b.r(8), 0x109u);
}

TEST(return_to_a_user_and_from_a_fast_interrupt) {
    Bench user;
    user.put(0x1100, {mtcr(4, 5)});
    user.start({mtcr(2, control::kEpc), mtcr(3, control::kEpsr), rte()}, kSup);
    user.r(2) = 0x1100;
    user.r(3) = psr::kEe | psr::kAf;
    CHECK_EQ(user.run(), int(vector::kPrivilege));
    CHECK_EQ(user.epc(), 0x1100u);
    CHECK_EQ(user.epsr(), psr::kEe | psr::kAf);

    Bench fast;
    fast.put(0x1100, {br(0, 0)});
    fast.start({mtcr(2, control::kFpc), mtcr(3, control::kFpsr), rfi()}, kSup);
    fast.r(2) = 0x1100;
    fast.r(3) = psr::kS | psr::kFe | psr::kC;
    CHECK_EQ(fast.run(), kNoException);
    CHECK_EQ(fast.machine.cpu.pc, 0x1100u);
    CHECK_EQ(fast.psr(), psr::kS | psr::kFe | psr::kC);
}

TEST(psrset_and_psrclr) {
    Bench b;
    b.start({psrset(kIe | kFe | kEe), mfcr(2, 0), psrclr(kIe), mfcr(3, 0), psrclr(kFe | kEe), mfcr(4, 0), psrset(kAf),
             mfcr(5, 0), psrclr(kAf), br(18, 18)},
            psr::kS);
    CHECK_EQ(b.run(), kNoException);
    CHECK_EQ(b.r(2), psr::kS | psr::kIe | psr::kFe | psr::kEe);
    CHECK_EQ(b.r(3), psr::kS | psr::kFe | psr::kEe);
    CHECK_EQ(b.r(4), psr::kS);
    CHECK_EQ(b.machine.cpu.alternate[5], psr::kS | psr::kAf);
}

TEST(low_power_instructions_wait) {
    for (const uint16_t word : {stop(), wait(), doze()}) {
        Bench b;
        b.start({movi(2, 1), word, movi(3, 1)}, kSup | psr::kIe);
        b.machine.run_until(1000);
        CHECK(b.machine.sleeping());
        CHECK_EQ(b.machine.cpu.pc, kCode + 4);
        CHECK_EQ(b.r(3), 0u);
    }
}
