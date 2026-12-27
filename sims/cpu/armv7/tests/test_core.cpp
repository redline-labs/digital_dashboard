// The Cortex-A9 core against the ARMv7-A manual where the random-program comparison with Unicorn
// (tools/unicorn_oracle.cpp, built by hand, never by CMake) cannot reach: memory and its addressing modes, unaligned
// and misaligned accesses, exceptions and their returns, banked registers, interrupts, the IT block, the exclusive
// monitor, the MMU's walks and faults, CP15, the VFP enable gate, the Advanced SIMD operations Unicorn gets wrong on an
// arm64 host, and the element/structure loads and stores. The decoders also get every 32-bit pattern's worth of random
// words, which they must survive.
//
// Programs are assembled once and checked in (programs.h); see the comment there.
#include <bit>
#include <cstdint>
#include <cstring>
#include <random>
#include <utility>
#include <vector>

#include "armv7/cpu.h"
#include "armv7/isa.h"
#include "mctest/test.h"
#include "programs.h"

using namespace sim::armv7;

namespace {

constexpr uint32_t kCode = 0x8000;
constexpr uint32_t kVectors = 0x9000;  // VBAR in these tests
constexpr uint32_t kData = 0x10000;
constexpr uint32_t kStack = 0x20000;
constexpr uint32_t kRamSize = 0x100000;

// One core on 1 MB of RAM at 0, through the MMU when SCTLR.M is set. An unaligned access to Normal memory is split
// into bytes (the part does it in hardware); to Device or Strongly-ordered memory it is an alignment fault.
struct Env {
    CpuState* s = nullptr;
    std::vector<uint8_t> ram = std::vector<uint8_t>(kRamSize, 0);
    std::vector<Vector> exceptions;
    bool irq = false;
    bool monitor = false;
    uint32_t monitor_addr = 0;
    uint64_t limit = ~uint64_t(0);
    uint32_t stop_at = 0xFFFFFFFF;
    bool stop_on_exception = false;
    unsigned translation_changes = 0;

    bool read_phys(uint32_t pa, uint32_t* v) {
        if (pa + 4 > ram.size()) return false;
        std::memcpy(v, &ram[pa], 4);
        return true;
    }
    Fault xlate(uint32_t va, Access a, bool user, Translation* t) {
        return translate(*s, va, a, user, [this](uint32_t pa, uint32_t* v) { return read_phys(pa, v); }, t);
    }
    Fault access(uint32_t va, unsigned size, uint32_t* v, bool write, bool user) {
        Translation t;
        if (const Fault f = xlate(va, write ? Access::Write : Access::Read, user, &t)) return f;
        if ((va & (size - 1)) != 0 && t.type != MemType::Normal) return {fs::kAlignment, 0};
        if ((va & (size - 1)) != 0 && ((va & 0xFFF) + size > 0x1000)) {
            // crosses a page: byte by byte, each translated
            uint32_t r = 0;
            for (unsigned i = 0; i < size; ++i) {
                uint32_t b = write ? (*v >> (8 * i)) & 0xFF : 0;
                if (const Fault f = access(va + i, 1, &b, write, user)) return f;
                r |= b << (8 * i);
            }
            if (!write) *v = r;
            return {};
        }
        if (t.pa + size > ram.size()) return {fs::kExternal, 0};
        if (write) {
            for (unsigned i = 0; i < size; ++i) ram[t.pa + i] = static_cast<uint8_t>(*v >> (8 * i));
        } else {
            uint32_t r = 0;
            for (unsigned i = 0; i < size; ++i) r |= uint32_t(ram[t.pa + i]) << (8 * i);
            *v = r;
        }
        return {};
    }

    Fault fetch16(uint32_t va, uint16_t* hw) {
        Translation t;
        if (const Fault f = xlate(va, Access::Execute, !s->privileged(), &t)) return f;
        *hw = static_cast<uint16_t>(ram[t.pa] | (ram[t.pa + 1] << 8));
        return {};
    }
    Fault fetch32(uint32_t va, uint32_t* w) {
        Translation t;
        if (const Fault f = xlate(va, Access::Execute, !s->privileged(), &t)) return f;
        std::memcpy(w, &ram[t.pa], 4);
        return {};
    }
    Fault load(uint32_t va, unsigned size, uint32_t* v, bool user) {
        return access(va, size, v, false, user || !s->privileged());
    }
    Fault store(uint32_t va, unsigned size, uint32_t v, bool user) {
        if (monitor && va == monitor_addr) monitor = false;
        return access(va, size, &v, true, user || !s->privileged());
    }
    Fault exclusive_mark(uint32_t va, unsigned) {
        monitor = true;
        monitor_addr = va;
        return {};
    }
    Fault exclusive_check(uint32_t va, unsigned, bool* pass) {
        *pass = monitor && monitor_addr == va;
        monitor = false;
        return {};
    }
    void exclusive_clear() { monitor = false; }
    void translation_changed(bool) { ++translation_changes; }
    void privilege_changed() {}
    void code_changed() {}
    void send_event() {}
    uint64_t cycle_limit() const { return limit; }
    bool irq_pending() const { return irq; }
    bool fiq_pending() const { return false; }
    bool watching() const { return true; }
    bool pc_watched(uint32_t pc) const { return pc == stop_at; }
    Stop on_exception(Vector v, uint32_t) {
        exceptions.push_back(v);
        return stop_on_exception ? Stop{StopKind::Break, 0, 0} : Stop{};
    }

    void put32(uint32_t addr, uint32_t v) { std::memcpy(&ram[addr], &v, 4); }
    uint32_t get32(uint32_t addr) const {
        uint32_t v = 0;
        std::memcpy(&v, &ram[addr], 4);
        return v;
    }
    template <size_t N>
    void put(uint32_t addr, const uint32_t (&words)[N]) {
        for (size_t i = 0; i < N; ++i) put32(addr + 4 * static_cast<uint32_t>(i), words[i]);
    }
};

struct Core {
    CpuState s;
    Env env;

    Core() {
        env.s = &s;
        s.cp15.vbar = kVectors;
        s.r[13] = kStack;
        s.cp15.cpacr = 0x00F00000;
        s.fpexc = kFpexcEn;
        s.pc = kCode;
    }

    // Runs from s.pc until the pc reaches `end` or `max` instructions have run. A yield (a failed STREX, YIELD) only
    // offers another core the bus; there is none, so the run goes on.
    Stop run_to(uint32_t end, uint64_t max = 1000) {
        env.stop_at = end;
        env.limit = s.cycles + max;
        for (;;) {
            const Stop st = interpret(s, env);
            if (st.kind != StopKind::Yield) {
                return st;
            }
        }
    }
    template <size_t N>
    Stop run(const uint32_t (&prog)[N], uint32_t at = kCode) {
        env.put(at, prog);
        s.pc = at;
        return run_to(at + 4 * static_cast<uint32_t>(N));
    }
};

// ---------------------------------------------------------------------------------------------- memory

TEST(load_store_addressing_modes) {
    Core c;
    for (uint32_t i = 0; i < 16; ++i) c.env.put32(kData + 4 * i, 0x11111111u * (i + 1));
    c.s.r[0] = kData;
    c.s.r[5] = 6;
    c.s.r[14] = 0xABCD0000;
    c.run(programs::load_store, kCode);
    CHECK_EQ(c.s.r[1], 0x22222222u);        // [r0, #4]
    CHECK_EQ(c.s.r[2], 0x33333333u);        // [r0, #8]!  -> r0 = kData + 8
    CHECK_EQ(c.s.r[3], 0x33333333u);        // [r0], #4   -> r0 = kData + 12
    CHECK_EQ(c.s.r[0], kData + 12);
    CHECK_EQ(c.env.ram[kData + 11], 0x22);  // strb r1, [r0, #-1]
    CHECK_EQ(c.s.r[4], 0x4444u);             // ldrsh [r0, #2]: positive
    CHECK_EQ(c.s.r[6], 0x44444444u);         // ldrd
    CHECK_EQ(c.s.r[7], 0x55555555u);
    CHECK_EQ(c.s.r[8], 0x22222222u);         // push {r1-r3, lr}; pop {r8-r11}
    CHECK_EQ(c.s.r[9], 0x33333333u);
    CHECK_EQ(c.s.r[10], 0x33333333u);
    CHECK_EQ(c.s.r[11], 0xABCD0000u);
    CHECK_EQ(c.s.r[13], kStack);
    CHECK_EQ(c.s.r[12], 0x2222u);            // ldrh [r0, -r5]: kData + 6
    CHECK(c.env.exceptions.empty());
}

TEST(ldm_loading_pc_interworks) {
    Core c;
    c.env.put32(kData, 0x77);
    c.env.put32(kData + 4, 0x9001);  // a Thumb address
    c.s.r[1] = kData;
    c.env.put(kCode, programs::ldm_pc_thumb);
    c.run_to(0x9000);
    CHECK_EQ(c.s.r[2], 0x77u);
    CHECK_EQ(c.s.pc, 0x9000u);
    CHECK(c.s.thumb());
}

TEST(unaligned_load_without_and_with_alignment_checking) {
    Core c;
    c.env.put32(kData, 0x44332211);
    c.env.put32(kData + 4, 0x88776655);
    c.s.r[0] = kData + 1;
    // The MMU is off: data accesses are Strongly-ordered, so even with SCTLR.A clear an unaligned word faults.
    c.run(programs::unaligned_load);
    CHECK_EQ(c.env.exceptions.size(), size_t(1));
    CHECK(c.env.exceptions.at(0) == Vector::DataAbort);
    CHECK_EQ(c.s.cp15.dfsr & 0x40F, 0x1u);
    CHECK_EQ(c.s.cp15.dfar, kData + 1);
}

// A flat section map of the first 1 MB, Normal memory, full access, domain 0.
void flat_map(Core& c, uint32_t table = 0x40000) {
    c.env.put32(table, 0x00000000 | (3u << 10) | (1u << 3) | (1u << 2) | 2);  // C B: Normal write-back
    c.s.cp15.ttbr0 = table;
    c.s.cp15.dacr = 1;  // domain 0: client
    c.s.cp15.sctlr |= kSctlrM;
}

TEST(unaligned_load_from_normal_memory) {
    Core c;
    flat_map(c);
    c.env.put32(kData, 0x44332211);
    c.env.put32(kData + 4, 0x88776655);
    c.s.r[0] = kData + 1;
    c.run(programs::unaligned_load);
    CHECK(c.env.exceptions.empty());
    CHECK_EQ(c.s.r[1], 0x55443322u);
    // SCTLR.A makes the same access fault
    c.s.cp15.sctlr |= kSctlrA;
    c.s.r[1] = 0;
    c.run(programs::unaligned_load);
    CHECK_EQ(c.env.exceptions.size(), size_t(1));
    CHECK_EQ(c.s.cp15.dfsr & 0x40F, 0x1u);
}

// ------------------------------------------------------------------------------------- exceptions, modes

TEST(svc_enters_supervisor_and_movs_pc_lr_returns) {
    Core c;
    c.env.put(kVectors + 8, programs::svc_return);
    c.s.cpsr = uint32_t(Mode::Usr) | kCpsrZ;  // User, Z set
    c.s.r[14] = 0x1234;                        // User's LR
    c.run(programs::svc_call);
    CHECK_EQ(c.env.exceptions.size(), size_t(1));
    CHECK(c.env.exceptions.at(0) == Vector::Svc);
    CHECK_EQ(c.s.r[0], 1u);
    CHECK_EQ(c.s.r[1], 2u);
    CHECK_EQ(c.s.r[5], kCode + 8);              // LR_svc: the instruction after the SVC
    CHECK_EQ(c.s.mode(), uint32_t(Mode::Usr));  // back in User
    CHECK((c.s.cpsr & kCpsrZ) != 0);            // the flags came back from SPSR_svc
    CHECK_EQ(c.s.r[14], 0x1234u);               // User's LR untouched
}

TEST(banked_sp_and_fiq_r8) {
    Core c;
    c.run(programs::banked);
    CHECK_EQ(c.s.mode(), uint32_t(Mode::Svc));
    CHECK_EQ(c.s.r[9], 0x1000u);   // SVC's SP survived the trip through IRQ and FIQ
    CHECK_EQ(c.s.r[10], 1u);       // ... and so did r8, which FIQ banks
    CHECK_EQ(c.s.banked_sp_lr[size_t(Bank::Irq)][0], 0x2000u);
    CHECK_EQ(c.s.banked_sp_lr[size_t(Bank::Fiq)][0], 0x3000u);
    CHECK_EQ(c.s.fiq_r8_12[0], 2u);
}

TEST(irq_taken_when_unmasked_and_returns) {
    Core c;
    c.env.put(kVectors + 0x18, programs::irq_handler);
    c.s.cpsr = uint32_t(Mode::Svc);  // I clear
    c.env.irq = true;
    c.env.put(kCode, programs::nops);
    c.s.pc = kCode;
    // One instruction into the handler the line is dropped (as a handler would clear the source).
    c.env.stop_at = kVectors + 0x18;
    c.env.limit = 100;
    c.run_to(kVectors + 0x18);
    CHECK(c.env.exceptions.size() == 1 && c.env.exceptions.at(0) == Vector::Irq);
    CHECK_EQ(c.s.mode(), uint32_t(Mode::Irq));
    CHECK((c.s.cpsr & kCpsrI) != 0);
    CHECK_EQ(c.s.r[14], kCode + 4);  // the interrupted instruction + 4
    c.env.irq = false;
    c.run_to(kCode + 12);
    CHECK_EQ(c.s.r[7], 7u);
    CHECK_EQ(c.s.mode(), uint32_t(Mode::Svc));
    CHECK_EQ(c.s.r[0], 1u);
    CHECK_EQ(c.s.r[2], 3u);
}

TEST(irq_masked_is_not_taken) {
    Core c;
    c.s.cpsr = uint32_t(Mode::Svc) | kCpsrI;
    c.env.irq = true;
    c.run(programs::nops);
    CHECK(c.env.exceptions.empty());
    CHECK_EQ(c.s.r[2], 3u);
}

// --------------------------------------------------------------------------------------------- Thumb

TEST(it_block_conditions_and_flag_setting) {
    Core c;
    c.s.cpsr = uint32_t(Mode::Svc) | kCpsrT;
    c.s.r[1] = c.s.r[2] = c.s.r[3] = c.s.r[4] = c.s.r[5] = c.s.r[6] = 0x55;
    c.env.put(kCode, programs::it_block);
    c.s.pc = kCode;
    c.run_to(kCode + 0x16);
    CHECK_EQ(c.s.r[1], 1u);           // it eq: taken
    CHECK_EQ(c.s.r[2], 0x55u);        // ite ne: the then is skipped ...
    CHECK_EQ(c.s.r[3], 3u);           // ... the else taken
    CHECK_EQ(c.s.r[6], 0xFFFFFFFFu);  // mvn inside IT ...
    CHECK((c.s.cpsr & kCpsrN) == 0);  // ... does not set the flags it would outside
    CHECK_EQ(c.s.r[4], 0x55u);        // itt ne: both skipped
    CHECK_EQ(c.s.r[5], 0x55u);
    CHECK_EQ(c.s.itstate(), 0u);
}

TEST(thumb_bl_and_blx_switch_state) {
    Core c;
    c.s.cpsr = uint32_t(Mode::Svc) | kCpsrT;
    c.env.put(kCode, programs::thumb_bl_blx);
    c.s.pc = kCode;
    c.run_to(kCode + 0x10);
    CHECK_EQ(c.s.r[9], 9u);
    CHECK(!c.s.thumb());
    CHECK_EQ(c.s.r[14], (kCode + 0x0A) | 1u);  // the BLX's return, a Thumb address
}

TEST(tbb_branches_by_table) {
    for (uint32_t i = 0; i < 3; ++i) {
        Core c;
        c.s.cpsr = uint32_t(Mode::Svc) | kCpsrT;
        c.s.r[0] = i;
        c.env.put(kCode, programs::tbb);
        c.s.pc = kCode;
        c.run_to(kCode + 0x0E);
        CHECK_EQ(c.s.r[1], i == 0 ? 1u : 0u);
        CHECK_EQ(c.s.r[2], i <= 1 ? 2u : 0u);
        CHECK_EQ(c.s.r[3], 3u);
    }
}

// --------------------------------------------------------------------------------------------- exclusives

TEST(exclusive_monitor) {
    Core c;
    c.env.put32(kData, 5);
    c.s.r[0] = kData;
    c.s.r[3] = 9;
    c.run(programs::exclusives);
    CHECK_EQ(c.s.r[1], 5u);
    CHECK_EQ(c.s.r[2], 0u);  // the first STREX succeeds ...
    CHECK_EQ(c.s.r[4], 1u);  // ... and clears the monitor
    CHECK_EQ(c.s.r[5], 9u);
    CHECK_EQ(c.s.r[6], 1u);  // CLREX
    CHECK_EQ(c.env.get32(kData), 9u);
}

// --------------------------------------------------------------------------------------------- MMU

TEST(mmu_section_and_small_page) {
    Core c;
    const uint32_t l1 = 0x40000, l2 = 0x44000;
    c.env.put32(l1 + 0 * 4, 0x00000000 | (3u << 10) | 2);                // VA 0 MB: flat
    c.env.put32(l1 + 3 * 4, l2 | 1);                                       // VA 3 MB: a page table
    c.env.put32(l2 + 1 * 4, 0x00012000 | (3u << 4) | 2);                   // VA 0x301000 -> PA 0x12000
    c.env.put32(0x12010, 0xFEEDF00D);
    c.env.put32(0x500, 0xCAFE);
    c.s.r[0] = l1;
    c.s.r[1] = 1;  // DACR: domain 0 client
    c.s.r[4] = 0x00301010;
    c.s.r[6] = 0x500;
    c.run(programs::mmu_on);
    CHECK(c.env.exceptions.empty());
    CHECK((c.s.cp15.sctlr & kSctlrM) != 0);
    CHECK_EQ(c.s.r[3], 0xFEEDF00Du);
    CHECK_EQ(c.s.r[5], 0xCAFEu);
    CHECK(c.env.translation_changes >= 3);
}

TEST(mmu_faults_report_status_and_address) {
    // translation fault (unmapped section)
    {
        Core c;
        flat_map(c);
        c.s.r[0] = 0x00500004;
        c.run(programs::load_r1);
        CHECK(c.env.exceptions.size() == 1 && c.env.exceptions.at(0) == Vector::DataAbort);
        CHECK_EQ(c.s.cp15.dfsr & 0x40F, uint32_t(fs::kTranslationSection));
        CHECK_EQ(c.s.cp15.dfar, 0x00500004u);
    }
    // permission fault: a privileged read-only section (AP[2] = 1, AP[1:0] = 01), written
    {
        Core c;
        flat_map(c);
        c.env.put32(0x40000 + 2 * 4, 0x00000000 | (1u << 15) | (1u << 10) | 2);
        c.s.r[0] = 0x00200010;
        c.s.r[1] = 3;
        c.run(programs::store_r1);
        CHECK(c.env.exceptions.size() == 1 && c.env.exceptions.at(0) == Vector::DataAbort);
        CHECK_EQ(c.s.cp15.dfsr & 0x40F, uint32_t(fs::kPermissionSection));
        CHECK((c.s.cp15.dfsr & 0x800) != 0);  // WnR
        CHECK_EQ(c.s.cp15.dfar, 0x00200010u);
        CHECK_EQ(c.s.r[14], kCode + 8);       // LR_abt: the aborted instruction + 8
        CHECK_EQ(c.s.mode(), uint32_t(Mode::Abt));
    }
    // domain fault: domain 2, no access in DACR
    {
        Core c;
        flat_map(c);
        c.env.put32(0x40000 + 2 * 4, 0x00000000 | (2u << 5) | (3u << 10) | 2);
        c.s.r[0] = 0x00200000;
        c.run(programs::load_r1);
        CHECK_EQ(c.s.cp15.dfsr & 0x40F, uint32_t(fs::kDomainSection));
        CHECK_EQ((c.s.cp15.dfsr >> 4) & 0xF, 2u);
    }
    // execute-never: a prefetch abort, reported in IFSR/IFAR
    {
        Core c;
        flat_map(c);
        c.env.put32(0x40000, 0x00000000 | (3u << 10) | (1u << 4) | 2);  // XN
        c.env.stop_on_exception = true;  // the vectors are in the same never-executable section
        c.run(programs::nops);
        CHECK(c.env.exceptions.size() >= 1 && c.env.exceptions.at(0) == Vector::PrefetchAbort);
        CHECK_EQ(c.s.cp15.ifsr & 0x40F, uint32_t(fs::kPermissionSection));
        CHECK_EQ(c.s.cp15.ifar, kCode);
    }
}

TEST(mmu_ttbcr_splits_between_the_tables) {
    Core c;
    // N = 1: VAs below 2 GB walk TTBR0, the rest TTBR1. TTBR0's table is then 8 KB, aligned to 8 KB only.
    const uint32_t t0 = 0x42000, t1 = 0x48000;
    c.env.put32(t0 + 0, (3u << 10) | 2);                       // VA 0: flat
    c.env.put32(t1 + (0x800u << 2), 0x00000000 | (3u << 10) | 2);  // VA 0x80000000 -> PA 0
    c.s.cp15.ttbr0 = t0;
    c.s.cp15.ttbr1 = t1;
    c.s.cp15.ttbcr = 1;
    c.s.cp15.dacr = 1;
    c.s.cp15.sctlr |= kSctlrM;
    c.env.put32(0x600, 0x5A5A);
    c.s.r[0] = 0x80000600;
    c.run(programs::load_r1);
    CHECK(c.env.exceptions.empty());
    CHECK_EQ(c.s.r[1], 0x5A5Au);
}

// ------------------------------------------------------------------------------------------------ CP15

TEST(cp15_identification) {
    Core c;
    c.s.mpidr = 0x80000001;
    c.run(programs::cp15_ids);
    CHECK_EQ(c.s.r[0], kMidr);
    CHECK_EQ(c.s.r[2], kCcsidrInsn);  // CSSELR = 1: the instruction cache
    CHECK_EQ(c.s.r[3], kCcsidrData);
    CHECK_EQ(c.s.r[4], 0x80000001u);
}

// ------------------------------------------------------------------------------------------- VFP gate

TEST(vfp_gate_cpacr_and_fpexc) {
    {
        Core c;
        c.s.cp15.cpacr = 0;
        c.run(programs::vfp_add);
        CHECK(c.env.exceptions.size() == 1 && c.env.exceptions.at(0) == Vector::Undefined);
    }
    {
        Core c;
        c.s.fpexc = 0;
        c.run(programs::vfp_add);
        CHECK(c.env.exceptions.size() == 1 && c.env.exceptions.at(0) == Vector::Undefined);
    }
    {
        // FPEXC itself stays readable by privileged code with EN clear: that is how the enable is done
        Core c;
        c.s.fpexc = 0;
        c.run(programs::vmrs_fpexc);
        CHECK(c.env.exceptions.empty());
        CHECK_EQ(c.s.r[0], 0u);
    }
}

// ---------------------------------------------------------------------------------------- Advanced SIMD

TEST(neon_64_bit_elements_and_absolute_difference) {
    Core c;
    c.s.d[1] = 0xF0000000FFFFFFFFull;
    c.s.d[2] = 0x0000000000000001ull;
    // VABD.S32 in infinite precision: 0x7FF80000 - (int32)0x8474C3AD does not fit in 32 bits, and its low 32 bits
    // are the answer (not the absolute value of the wrapped difference).
    c.s.d[7] = 0x7FF8000000000005ull;
    c.s.d[8] = 0x8474C3AD00000009ull;
    c.s.d[9] = 0x0000000100000001ull;
    c.run(programs::neon_d64);
    CHECK_EQ(c.s.d[0], 0xF000000100000000ull);  // carries across the 32-bit halves
    CHECK_EQ(c.s.d[3], 0xF0000000FFFFFFFEull);
    CHECK_EQ(c.s.d[4], 0xFFFFFFFFFFFFFFFFull);  // saturated
    CHECK((c.s.fpscr & kFpscrQc) != 0);
    CHECK_EQ(c.s.d[5], 0xFF0000000FFFFFFFull);  // arithmetic shift right by 4
    CHECK_EQ(c.s.d[6], 0xFB833C5300000004ull);
    CHECK_EQ(c.s.d[9], 0xFB833C5400000005ull);
}

TEST(neon_element_and_structure_transfers) {
    Core c;
    for (uint32_t i = 0; i < 64; ++i) c.env.ram[kData + i] = static_cast<uint8_t>(i);
    c.s.r[0] = kData;
    c.s.r[1] = kData + 0x100;
    c.s.r[2] = kData;
    c.s.r[3] = kData + 8;
    c.s.r[4] = kData;
    c.s.r[5] = 0x40;
    c.s.d[2] = 0x0807060504030201ull;
    c.s.d[9] = 0;
    c.run(programs::neon_ldst);
    CHECK(c.env.exceptions.empty());
    CHECK_EQ(c.s.d[0], 0x0706050403020100ull);  // vld1.32 {d0-d1}, [r0]!
    CHECK_EQ(c.s.d[1], 0x0F0E0D0C0B0A0908ull);
    CHECK_EQ(c.s.r[0], kData + 16);
    CHECK_EQ(c.env.get32(kData + 0x100), 0x04030201u);  // vst1.8 {d2}
    // vld2.16 {d4-d7}: d4/d6 from the first 16 bytes (even/odd halfwords), d5/d7 from the next 16
    CHECK_EQ(c.s.d[4], 0x0D0C090805040100ull);
    CHECK_EQ(c.s.d[6], 0x0F0E0B0A07060302ull);
    CHECK_EQ(c.s.d[5], 0x1D1C191815141110ull);
    CHECK_EQ(c.s.d[7], 0x1F1E1B1A17161312ull);
    CHECK_EQ(c.s.d[8], 0x0B0A09080B0A0908ull);  // vld1.32 {d8[]}: to every lane
    CHECK_EQ(c.s.d[9], 0x00000908ull << 32);    // vld1.16 {d9[2]}: one lane
    // vld3.8 {d10-d12}: de-interleaved by three, then r4 += r5
    CHECK_EQ(c.s.d[10], 0x15120F0C09060300ull);
    CHECK_EQ(c.s.d[11], 0x1613100D0A070401ull);
    CHECK_EQ(c.s.d[12], 0x1714110E0B080502ull);
    CHECK_EQ(c.s.r[4], kData + 0x40);
}

TEST(neon_alignment_fault_leaves_registers) {
    Core c;
    c.s.r[0] = kData + 4;  // :64 needs 8-byte alignment
    c.s.d[0] = 0x1234;
    c.run(programs::neon_align);
    CHECK(c.env.exceptions.size() == 1 && c.env.exceptions.at(0) == Vector::DataAbort);
    CHECK_EQ(c.s.cp15.dfsr & 0x40F, 0x1u);
    CHECK_EQ(c.s.d[0], 0x1234ull);
}

// ---------------------------------------------------------------------------------- floating point edges

TEST(fz_flushes_tiny_results_with_underflow_only) {
    uint32_t fpscr = kFpscrFz;
    const fp::Env e = fp::vfp_env(&fpscr);
    // 2^-126 * 0.75 is tiny before rounding: with FZ it is +0, UFC set, IXC not
    const uint32_t r = fp::mul32(e, 0x00800000u, 0x3F400000u);
    CHECK_EQ(r, 0u);
    CHECK((fpscr & kFpscrUfc) != 0);
    CHECK((fpscr & kFpscrIxc) == 0);
    // 2^-126 * (1 - 2^-24) rounds UP to the smallest normal, but was tiny before rounding: still flushed
    fpscr = kFpscrFz;
    CHECK_EQ(fp::mul32(fp::vfp_env(&fpscr), 0x00800000u, 0x3F7FFFFFu), 0u);
    CHECK((fpscr & kFpscrUfc) != 0);
    // a denormal input is flushed and flagged IDC
    fpscr = kFpscrFz;
    const uint32_t s = fp::add32(fp::vfp_env(&fpscr), 0x00000001u, 0x3F800000u);
    CHECK_EQ(s, 0x3F800000u);
    CHECK((fpscr & kFpscrIdc) != 0);
}

// Each rounding mode, and the flags each operation raises, operation by operation: the host's rounding mode and
// flags are borrowed for every operation and must be the FPSCR's during it, and neither may leak into the next one.
TEST(rounding_modes_and_flags_per_operation) {
    constexpr uint32_t kRn = 0u << 22, kRp = 1u << 22, kRm = 2u << 22, kRz = 3u << 22;
    struct Case {
        uint32_t mode, a, b, want;
    };
    // 1 + 2^-24 is halfway between 1 and the next float: ties to even, or the direction asked for
    for (const Case& c : {Case{kRn, 0x3F800000u, 0x33800000u, 0x3F800000u}, Case{kRp, 0x3F800000u, 0x33800000u, 0x3F800001u},
                          Case{kRm, 0x3F800000u, 0x33800000u, 0x3F800000u}, Case{kRz, 0x3F800000u, 0x33800000u, 0x3F800000u},
                          Case{kRn, 0xBF800000u, 0xB3800000u, 0xBF800000u}, Case{kRp, 0xBF800000u, 0xB3800000u, 0xBF800000u},
                          Case{kRm, 0xBF800000u, 0xB3800000u, 0xBF800001u}, Case{kRz, 0xBF800000u, 0xB3800000u, 0xBF800000u}}) {
        uint32_t fpscr = c.mode;
        CHECK_EQ(fp::add32(fp::vfp_env(&fpscr), c.a, c.b), c.want);
        CHECK_EQ(fpscr & 0x9Fu, kFpscrIxc);
    }
    // 1/3, and the same in double precision for 1 + 2^-53
    for (const auto& [mode, want] : {std::pair{kRn, 0x3EAAAAABu}, std::pair{kRp, 0x3EAAAAABu}, std::pair{kRm, 0x3EAAAAAAu},
                                     std::pair{kRz, 0x3EAAAAAAu}}) {
        uint32_t fpscr = mode;
        CHECK_EQ(fp::div32(fp::vfp_env(&fpscr), 0x3F800000u, 0x40400000u), want);
    }
    uint32_t fpscr = kRp;
    CHECK_EQ(fp::add64(fp::vfp_env(&fpscr), 0x3FF0000000000000ull, 0x3CA0000000000000ull), 0x3FF0000000000001ull);
    fpscr = kRn;
    CHECK_EQ(fp::add64(fp::vfp_env(&fpscr), 0x3FF0000000000000ull, 0x3CA0000000000000ull), 0x3FF0000000000000ull);
    // 2^24 + 1 does not fit a float
    fpscr = kRp;
    CHECK_EQ(fp::fixed_to_f32(fp::vfp_env(&fpscr), 0x01000001u, 0, 32, false), 0x4B800001u);
    fpscr = kRn;
    CHECK_EQ(fp::fixed_to_f32(fp::vfp_env(&fpscr), 0x01000001u, 0, 32, false), 0x4B800000u);

    // inexact by a residual far below the result (the error term must still see it), and exact ones that are not
    struct Flagged {
        uint32_t (*op)(fp::Env, uint32_t, uint32_t);
        uint32_t a, b, want, flags;
    };
    for (const Flagged& c : {Flagged{fp::add32, 0x4E800000u, 0x3F800000u, 0x4E800000u, kFpscrIxc},   // 2^30 + 1
                             Flagged{fp::add32, 0x3F800000u, 0x30800000u, 0x3F800000u, kFpscrIxc},   // 1 + 2^-30
                             Flagged{fp::sub32, 0x3F800000u, 0x30800000u, 0x3F800000u, kFpscrIxc},   // 1 - 2^-30
                             Flagged{fp::add32, 0x4B000000u, 0x3F800000u, 0x4B000001u, 0u},          // 2^23 + 1
                             Flagged{fp::sub32, 0x3F800000u, 0x3F800000u, 0x00000000u, 0u},          // +0
                             Flagged{fp::mul32, 0x3EAAAAABu, 0x40400000u, 0x3F800000u, kFpscrIxc},   // (1/3) * 3
                             Flagged{fp::mul32, 0x3FC00000u, 0x40000000u, 0x40400000u, 0u},          // 1.5 * 2
                             Flagged{fp::mul32, 0x80000000u, 0x40000000u, 0x80000000u, 0u},          // -0 * 2
                             Flagged{fp::mul32, 0x3F800001u, 0x3F800001u, 0x3F800002u, kFpscrIxc}}) {
        fpscr = kRn;
        CHECK_EQ(c.op(fp::vfp_env(&fpscr), c.a, c.b), c.want);
        CHECK_EQ(fpscr & 0x9Fu, c.flags);
    }
    fpscr = kRn;
    CHECK_EQ(fp::mul64(fp::vfp_env(&fpscr), 0x3FF0000000000001ull, 0x3FF0000000000001ull), 0x3FF0000000000002ull);
    CHECK_EQ(fpscr & 0x9Fu, kFpscrIxc);
    fpscr = kRn;
    CHECK_EQ(fp::sub64(fp::vfp_env(&fpscr), 0x4330000000000000ull, 0x3FF0000000000000ull), 0x432FFFFFFFFFFFFEull);
    CHECK_EQ(fpscr & 0x9Fu, 0u);  // 2^52 - 1, exact
    // a product that underflows: tiny and inexact
    fpscr = kRn;
    CHECK_EQ(fp::mul32(fp::vfp_env(&fpscr), 0x00800001u, 0x3F000000u), 0x00400000u);
    CHECK_EQ(fpscr & 0x9Fu, kFpscrUfc | kFpscrIxc);

    // exact: no flags, even straight after an inexact operation in another mode
    fpscr = kRn;
    CHECK_EQ(fp::add32(fp::vfp_env(&fpscr), 0x3F800000u, 0x3F800000u), 0x40000000u);
    CHECK_EQ(fpscr & 0x9Fu, 0u);
    // overflow: infinity, or the largest finite value toward zero
    fpscr = kRn;
    CHECK_EQ(fp::mul32(fp::vfp_env(&fpscr), 0x7F7FFFFFu, 0x40000000u), 0x7F800000u);
    CHECK_EQ(fpscr & 0x9Fu, kFpscrOfc | kFpscrIxc);
    fpscr = kRz;
    CHECK_EQ(fp::mul32(fp::vfp_env(&fpscr), 0x7F7FFFFFu, 0x40000000u), 0x7F7FFFFFu);
    CHECK_EQ(fpscr & 0x9Fu, kFpscrOfc | kFpscrIxc);
    // division by zero, and 0/0
    fpscr = kRn;
    CHECK_EQ(fp::div32(fp::vfp_env(&fpscr), 0x3F800000u, 0u), 0x7F800000u);
    CHECK_EQ(fpscr & 0x9Fu, kFpscrDzc);
    fpscr = kRn;
    CHECK_EQ(fp::div32(fp::vfp_env(&fpscr), 0u, 0u), 0x7FC00000u);
    CHECK_EQ(fpscr & 0x9Fu, kFpscrIoc);

    // the host is left rounding to nearest: an RP operation, then the host's own arithmetic
    fpscr = kRp;
    (void)fp::add32(fp::vfp_env(&fpscr), 0x3F800000u, 0x33800000u);
    volatile float one = 1.0f, half_ulp = 0x1p-24f;
    CHECK_EQ(std::bit_cast<uint32_t>(one + half_ulp), 0x3F800000u);
}

TEST(nan_propagation_and_default_nan) {
    uint32_t fpscr = 0;
    // a signalling NaN wins over a quiet one and comes back quietened, with IOC
    const uint32_t r = fp::add32(fp::vfp_env(&fpscr), 0x7FC00001u, 0x7F800002u);
    CHECK_EQ(r, 0x7FC00002u);
    CHECK((fpscr & kFpscrIoc) != 0);
    fpscr = kFpscrDn;
    CHECK_EQ(fp::add32(fp::vfp_env(&fpscr), 0x7FC00001u, 0x3F800000u), 0x7FC00000u);
    // inf - inf is the default NaN, positive (x86 would make it negative)
    fpscr = 0;
    CHECK_EQ(fp::sub32(fp::vfp_env(&fpscr), 0x7F800000u, 0x7F800000u), 0x7FC00000u);
}

TEST(float_to_int_saturates) {
    uint32_t fpscr = 0;
    const fp::Env e = fp::vfp_env(&fpscr);
    CHECK_EQ(fp::f32_to_fixed(e, 0x4F800000u, 0, 32, false, true), 0x7FFFFFFFu);  // 2^32 -> INT_MAX
    CHECK_EQ(fp::f32_to_fixed(e, 0xBF800000u, 0, 32, true, true), 0u);            // -1 -> 0 unsigned
    CHECK_EQ(fp::f32_to_fixed(e, 0x7FC00000u, 0, 32, false, true), 0u);           // NaN -> 0
    CHECK((fpscr & kFpscrIoc) != 0);
}

// ---------------------------------------------------------------------------------- malformed input

TEST(simd_encodings_that_are_not_defined) {
    for (const uint32_t word : {
             0xF3B40101u, 0xF3B80081u, 0xF3B40501u, 0xF3BA0101u,  // vrev16.16; vrev32.32; vcnt.16; vuzp.32 d0, d1
             0xF3B50701u, 0xF3B10701u,                            // vabs.f16; vabs.f8
             0xF4210A3Du, 0xF421083Du, 0xF4210D3Du,               // two registers at a multiple of 32 bytes
             0xF4A10C1Fu, 0xF4A10FCFu,                            // vld1.8 {d0[]}, [r1:8]; vld4 of a size that is none
             0xF461E30Fu, 0xF4E1FC2Fu,                            // of d30 to d33; of d31 and d32
         }) {
        if (decode_arm(word).op != Op::Undefined) {
            mctest::check(false, disassemble(decode_arm(word), 0) + " is defined");
        }
    }
    for (const uint32_t word : {0xF3B00101u, 0xF3B40081u, 0xF3B00501u, 0xF3B60101u, 0xF3BA0142u, 0xF3B90701u,
                                0xF4210A2Du, 0xF421023Du, 0xF4A10FDFu, 0xF461C30Fu}) {
        CHECK(decode_arm(word).op != Op::Undefined);
    }
}

// The words and the texts are LLVM's.
TEST(the_extension_as_text) {
    struct Text {
        uint32_t word;
        const char* text;
    };
    for (const auto& [word, text] : std::to_array<Text>({
             {0xEEBF0A08, "vmov.f32 s0, #-1.5"},
             {0xEEB70BC1, "vcvt.f32.f64 s0, d1"},
             {0xEEF1FA10, "vmrs APSR_nzcv, fpscr"},
             {0xEEF80A10, "vmrs r0, fpexc"},
             {0xED910B02, "vldr d0, [r1, #0x8]"},
             {0xF2210111, "vmov d0, d1"},
             {0xF2810A12, "vmov.i16 d0, #0x1200"},
             {0xF387003F, "vmvn.i32 d0, #0xff"},
             {0xF2C00010, "vmov.i32 d16, #0x0"},
             {0xF3B30C01, "vdup.8 d0, d1[1]"},
             {0xEEA00B30, "vdup.16 q0, r0"},
             {0xF24208E4, "vadd.i8 q8, q9, q10"},
             {0xF34208E4, "vsub.i8 q8, q9, q10"},
             {0xF26208E4, "vadd.i32 q8, q9, q10"},
             {0xF2220401, "vshl.s32 d0, d1, d2"},
             {0xF2A30511, "vshl.i32 d0, d1, #3"},
             {0xF3A00091, "vshr.u64 d0, d1, #32"},
             {0xF3C80A11, "vmovl.u8 q8, d1"},
             {0xF3F60220, "vmovn.i32 d16, q8"},
             {0xF39C0812, "vqshrun.s32 d0, q1, #4"},
             {0xF3B10943, "vtbx.8 d0, {d1, d2}, d3"},
             {0xF2D2024B, "vmlal.s16 q8, d2, d3[1]"},
             {0xF3B10001, "vcgt.s8 d0, d1, #0"},
             {0xF3FD0E72, "vcvt.f32.u32 q8, q9, #3"},
             {0xF3BB0701, "vcvt.s32.f32 d0, d1"},
             {0xF2B20544, "vext.8 q0, q1, q2, #5"},
             {0xF4610AAD, "vld1.32 {d16, d17}, [r1:128]!"},
             {0xF461038F, "vld2.32 {d16, d17, d18, d19}, [r1]"},
             {0xF4A10342, "vld4.8 {d0[2], d1[2], d2[2], d3[2]}, [r1], r2"},
             {0xF4A10C6F, "vld1.16 {d0[], d1[]}, [r1]"},
             {0xF3BB0501, "vrecpe.f32 d0, d1"},
             {0xF3B00281, "vpaddl.u8 d0, d1"},
             {0xECB10B02, "vldmia r1!, {d0}"},
             {0xEE200B01, "vmul.f64 d0, d0, d1"},
             {0xEE300B02, "vadd.f64 d0, d0, d2"},
             {0xEE200A20, "vmul.f32 s0, s0, s1"},
             {0xEEF80AE0, "vcvt.f32.s32 s1, s1"},
             {0xEEB40BC1, "vcmpe.f64 d0, d1"},
             {0xBEB00B41, "vmovlt.f64 d0, d1"},
             {0xAEB00B41, "vmovge.f64 d0, d1"},
             {0xF2840F50, "vmov.f32 q0, #0.125"},
             {0xEE000A90, "vmov s1, r0"},
             {0xEEB70AC0, "vcvt.f64.f32 d0, s0"},
             {0xED800B02, "vstr d0, [r0, #0x8]"},
             {0xEEB10BC0, "vsqrt.f64 d0, d0"},
             {0xED2D8B02, "vstmdb sp!, {d8}"},
             {0xECBD8B02, "vldmia sp!, {d8}"},
             {0xEEE80A10, "vmsr fpexc, r0"},
         })) {
        CHECK_EQ(disassemble(decode_arm(word), 0), std::string(text));
    }
}

// Of the extension's instructions those that name registers of the core, or several
bool names_its_registers(const Insn& in) {
    const bool transfers = in.op >= Op::VLdr && in.op <= Op::VStm;
    const bool several = in.op == Op::VLdm || in.op == Op::VStm;
    const bool moves = in.op >= Op::VMovCoreS && in.op <= Op::VMsr;
    const bool structures = in.op >= Op::NeonLdStMulti && in.op <= Op::NeonLdStAll;
    const bool repeats = in.op == Op::NeonDup && NeonOp(in.sub) == NeonOp::VdupCore;
    return (!(transfers || structures) || in.rn < 16) && (!(moves || repeats) || in.rd < 16) &&
           (!moves || in.ra < 16) && (!structures || in.rm < 16) && (!several || in.rd + in.reglist <= 32) &&
           (in.op != Op::VMovCore2S || in.rm < 31);
}

TEST(decoders_survive_every_kind_of_word) {
    std::mt19937_64 rng(7);
    unsigned thumb32 = 0;
    for (int i = 0; i < 2000000; ++i) {
        const auto w = static_cast<uint32_t>(rng());
        const Insn a = decode_arm(w);
        CHECK(a.length == 4);
        (void)disassemble(a, 0x1000);
        const auto first = static_cast<uint16_t>(w >> 16);
        const Insn t = decode_thumb(first, static_cast<uint16_t>(w));
        if (t.length != (thumb_is_32bit(first) ? 4 : 2)) {
            CHECK(t.length == (thumb_is_32bit(first) ? 4 : 2));
            break;
        }
        thumb32 += t.length == 4;
        (void)disassemble(t, 0x1000);
        // Register numbers stay in range whatever the word, so an executor never indexes out of its files.
        CHECK(a.rd < 32 && a.rn < 32 && a.rm < 32 && a.ra < 32);
        CHECK(t.rd < 32 && t.rn < 32 && t.rm < 32 && t.ra < 32);
        for (const Insn& in : {a, t}) {  // (and the core has sixteen)
            const bool core = in.op < Op::VLdr;
            CHECK(!core || !has_shared_semantics(in) || (in.rd < 16 && in.rn < 16 && in.rm < 16 && in.ra < 16));
            CHECK(core || names_its_registers(in));
        }
    }
    CHECK(thumb32 > 0);
}

}  // namespace
