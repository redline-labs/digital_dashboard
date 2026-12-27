// The armv7 machine: the little-endian bus and its device windows, VFP transfers across a page into a device, VMSR
// changing how the VFP after it runs, Advanced SIMD structures and floating point, the JIT's chain table, flags kept
// across what leaves them alone, unaligned accesses by memory type, two cores in slices (a lock that holds, an unlocked
// counter that races, WFE/SEV), interrupts waking WFI, code that rewrites itself under the block engine, remapping, a
// device's event ending a slice, and snapshots. Each program-driven case runs on every engine and must agree.
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "armv7/machine.h"
#include "armv7/profile.h"
#include "common/mmio.h"
#include "machine_programs.h"
#include "mctest/test.h"

using namespace sim::armv7;
namespace mp = sim::armv7::machine_programs;

namespace {

constexpr uint32_t kRam = 0x00000000;
constexpr uint32_t kRamSize = 0x00100000;
constexpr uint32_t kCode0 = 0x1000;
constexpr uint32_t kCode1 = 0x3000;
constexpr uint32_t kVectors = 0x8000;
constexpr uint32_t kData = 0x10000;
constexpr uint32_t kDevice = 0xE0000000;

constexpr Engine kEngines[] = {Engine::Interpreter, Engine::Block, Engine::Jit};

const char* name(Engine e) {
    switch (e) {
        case Engine::Interpreter: return "interpreter";
        case Engine::Block: return "block";
        case Engine::Jit: return "jit";
    }
    return "?";
}

std::unique_ptr<Machine> make(Engine engine, unsigned cores, uint64_t quantum = 1000) {
    MachineConfig cfg;
    cfg.cores = cores;
    cfg.engine = engine;
    cfg.quantum_cycles = quantum;
    auto m = std::make_unique<Machine>(cfg);
    m->map_ram(kRam, kRamSize);
    for (unsigned i = 0; i < cores; ++i) {
        CpuState& s = m->core(i).state;
        s.cp15.vbar = kVectors;
        s.pc = i == 0 ? kCode0 : kCode1;
    }
    return m;
}

template <size_t N>
void put(Machine& m, uint32_t at, const uint32_t (&words)[N]) {
    CHECK(m.load_image(at, reinterpret_cast<const uint8_t*>(words), sizeof(words)));
}

uint32_t word(Machine& m, uint32_t pa) {
    uint32_t v = 0;
    std::memcpy(&v, m.host(pa), 4);
    return v;
}

// A register file that records what it is asked.
class Recorder final : public sim::common::MmioDevice {
   public:
    Recorder() : MmioDevice("recorder") {
    }
    struct Access {
        uint32_t offset;
        unsigned size;
        uint32_t value;
        bool write;
    };
    std::vector<Access> log;
    uint32_t read(uint32_t offset, unsigned size) override {
        const uint32_t v = 0x0A0B0C0Du + offset;
        log.push_back({offset, size, v, false});
        return size == 4 ? v : v & ((1u << (8 * size)) - 1);
    }
    void write(uint32_t offset, unsigned size, uint32_t value) override {
        log.push_back({offset, size, value, true});
    }
};

// A device with an event: records the times it was synced at.
class Ticker final : public sim::common::MmioDevice {
   public:
    explicit Ticker(uint64_t first) : MmioDevice("ticker", sim::common::Timing::Timed), next_(first) {
    }
    std::vector<uint64_t> synced;
    uint64_t next_event() const override {
        return next_;
    }
    void sync(uint64_t now) override {
        if (now >= next_) {
            synced.push_back(now);
            next_ = sim::kNever;
        }
    }
    uint32_t read(uint32_t, unsigned) override {
        return 0;
    }
    void write(uint32_t, unsigned, uint32_t value) override {
        next_ = host->now() + value;  // an event `value` ticks from now
    }

   private:
    uint64_t next_;
};

// ------------------------------------------------------------------------------------------------ the bus

TEST(device_window_sees_little_endian_values) {
    for (Engine e : kEngines) {
        auto m = make(e, 1);
        auto dev = std::make_shared<Recorder>();
        m->add(dev);
        m->map(kDevice, 0x1000, *dev);
        put(*m, kCode0, mp::device_access);
        CpuState& s = m->core(0).state;
        s.r[0] = kDevice;
        s.r[1] = 0x11223344;
        s.r[2] = 0x55;
        s.r[3] = 0x6677;
        m->run_until(200);
        const auto& log = dev->log;
        CHECK_EQ(log.size(), size_t(6) - 1);  // the unaligned word faults before reaching it
        CHECK(log.at(0).write && log.at(0).offset == 0 && log.at(0).size == 4 && log.at(0).value == 0x11223344);
        CHECK(log.at(1).write && log.at(1).offset == 5 && log.at(1).size == 1 && log.at(1).value == 0x55);
        CHECK(log.at(2).write && log.at(2).offset == 10 && log.at(2).size == 2 && log.at(2).value == 0x6677);
        CHECK_EQ(s.r[4], 0x0A0B0C0Du + 16);
        CHECK_EQ(s.r[5], (0x0A0B0C0Du + 18) & 0xFFFF);
        // MMU off: data is Strongly-ordered, so the unaligned word is an alignment fault, not split bytes
        CHECK_EQ(s.cp15.dfsr & 0x40F, 0x1u);
        CHECK_EQ(s.cp15.dfar, kDevice + 1);
        CHECK_EQ(s.mode(), uint32_t(Mode::Abt));
    }
}

// A VFP transfer whose words straddle the last page of RAM and a device: the device sees its half of every one. The
// JIT's native transfers must take the whole access to the bus here, not read on past the page.
TEST(vfp_transfer_across_a_page_reaches_the_device_beyond) {
    for (Engine e : kEngines) {
        auto m = make(e, 1);
        auto dev = std::make_shared<Recorder>();
        m->add(dev);
        m->map(kRamSize, 0x1000, *dev);
        put(*m, kCode0, mp::vfp_across_pages);
        const uint32_t last = kRamSize - 4;
        const uint32_t ram_word[] = {0x11111111u};
        put(*m, last, ram_word);
        CpuState& s = m->core(0).state;
        s.cp15.cpacr = 0x00F00000;
        s.fpexc = kFpexcEn;
        s.r[0] = last;
        s.d[1] = 0x2222222233333333ull;
        s.d[3] = 0x4444444455555555ull;
        m->run_until(200);
        CHECK_EQ(s.d[0], uint64_t(0x0A0B0C0Du) << 32 | 0x11111111u);
        CHECK_EQ(s.s(4), 0x33333333u);
        CHECK_EQ(s.s(5), 0x0A0B0C0Du);
        CHECK_EQ(s.s(12), 0x55555555u);
        CHECK_EQ(word(*m, last), 0x55555555u);
        const auto& log = dev->log;
        CHECK_EQ(log.size(), size_t(4));
        if (log.size() == 4) {
            CHECK(!log[0].write && log[0].offset == 0 && log[0].size == 4);
            CHECK(log[1].write && log[1].offset == 0 && log[1].value == 0x22222222u);
            CHECK(!log[2].write && log[2].offset == 0);
            CHECK(log[3].write && log[3].offset == 0 && log[3].value == 0x44444444u);
        }
        CHECK_EQ(s.pc, kCode0 + 0x18);  // asleep after the WFI
        if (e == Engine::Jit) {
            CHECK(m->jit_stats() && m->jit_stats()->native > 0);  // the non-crossing VLDR ran natively
        }
    }
}

// VMSR changes how the VFP after it runs -- its rounding mode, then whether it runs at all -- under every engine. The
// JIT decides once per block whether VFP may run natively; a VMSR has to end the block for that to hold.
TEST(vmsr_changes_how_the_vfp_after_it_runs) {
    for (Engine e : kEngines) {
        auto m = make(e, 1);
        const uint32_t undefined_returns[] = {0xE1B0F00Eu};  // movs pc, lr: on at the next instruction
        put(*m, kVectors + 4, undefined_returns);
        put(*m, kCode0, mp::vmsr_changes_how_vfp_runs);
        CpuState& s = m->core(0).state;
        s.cp15.cpacr = 0x00F00000;
        s.fpexc = kFpexcEn;
        s.set_s(1, 0x3F800000u);  // 1.0
        s.set_s(2, 0x33800000u);  // 2^-24: 1 + 2^-24 is halfway between 1 and the next float
        s.set_s(4, 0xDEADBEEFu);
        s.r[0] = 0x00400000u;  // RMode = round toward plus infinity
        s.r[1] = 0;
        m->run_until(200);
        CHECK_EQ(s.s(0), 0x3F800000u);  // to nearest: down to the even one
        CHECK_EQ(s.s(3), 0x3F800001u);  // toward plus infinity: up
        CHECK_EQ(s.s(4), 0xDEADBEEFu);  // the VFP disabled: undefined, so nothing written
        CHECK_EQ(s.fpscr, 0x00400000u | kFpscrIxc);
        CHECK_EQ(s.pc, kCode0 + 0x18);
    }
}

// The chain table is direct-mapped, so a block translated later can take a hot block's slot. The hot block must get it
// back when it next runs, or no exit can chain into it again: every turn of the loop below would go through the
// engine loop.
// Each pair of edge values with the flags clear before it: a random program has nearly always raised them already.
TEST(neon_float_edges_and_flags_agree_on_every_engine) {
    static constexpr uint32_t kProgram[] = {
        0xF2004D42,  // vadd.f32 q2, q0, q1
        0xF2206D42,  // vsub.f32 q3, q0, q1
        0xEEF10A10,  // vmrs r0, fpscr
        0xEEE13A10,  // vmsr fpscr, r3  (zero)
        0xF3008D52,  // vmul.f32 q4, q0, q1
        0xEEF11A10,  // vmrs r1, fpscr
        0xEAFFFFFE,  // b .
    };
    static constexpr uint32_t kValues[] = {
        0x00000000, 0x80000000, 0x00000001, 0x007FFFFF, 0x00800000, 0x80800000, 0x00800001, 0x00FFFFFF, 0x01000000,
        0x10000000, 0x9F812345, 0x1F800000, 0x20000000, 0x3EAAAAAB, 0x3F7FFFFF, 0x3F800000, 0xBFC00000, 0x4B000000,
        0x60000000, 0x7F7FFFFF, 0x7F800000, 0xFF800000, 0x7F800001, 0x7FC00000, 0xFFC12345};
    std::vector<std::unique_ptr<Machine>> machines;
    for (Engine e : kEngines) {
        machines.push_back(make(e, 1));
        put(*machines.back(), kCode0, kProgram);
    }
    const auto pair = [](uint32_t v) { return uint64_t(v) << 32 | v; };
    uint64_t until = 0;
    for (uint32_t a : kValues) {
        for (uint32_t b : kValues) {
            until += 100;
            CpuState end;
            for (size_t i = 0; i < machines.size(); ++i) {
                CpuState& s = machines[i]->core(0).state;
                s.cp15.cpacr = 0x00F00000;
                s.fpexc = kFpexcEn;
                s.fpscr = 0;
                s.r[3] = 0;
                s.pc = kCode0;
                s.d[0] = s.d[1] = pair(a);
                s.d[2] = s.d[3] = pair(b);
                machines[i]->run_until(until);
                if (i == 0) {
                    end = s;
                }
                CHECK(s.d == end.d && s.r[0] == end.r[0] && s.r[1] == end.r[1]);
            }
        }
    }
}

TEST(jit_block_evicted_from_the_chain_table_chains_again) {
    auto m = make(Engine::Jit, 1);
    const uint32_t loop = kCode0 + 0x20;
    const uint32_t rival = loop + 2 * jit::kChainTableSize;  // the same slot: the table is indexed by key >> 1
    put(*m, kCode0, mp::chain_after_eviction);
    const uint32_t bx_lr[] = {0xE12FFF1Eu};
    put(*m, rival, bx_lr);
    CpuState& s = m->core(0).state;
    const uint32_t turns = 3000;
    s.r[4] = turns;
    s.r[5] = rival;
    m->run_until(10'000);
    CHECK_EQ(s.r[2], 0u);
    CHECK_EQ(s.pc, kCode0 + 0x18);  // asleep after the WFI
    const jit::JitStatistics* js = m->jit_stats();
    CHECK(js != nullptr);
    if (js) {
        CHECK(js->blocks_run < turns / 10);  // the loop's exits chain: the engine loop sees one entry per slice
    }
}

// Advanced SIMD: VLD2 de-interleaving with writeback, VST1 with a register post-index, an aligned VLD1 and a misaligned
// one that faults, and floating point in the standard FPSCR value (flush to zero, default NaN), whatever the FPSCR's
// own mode -- the JIT runs these natively, the rest of the time in the host's mode.
TEST(neon_structures_and_float_agree_on_every_engine) {
    for (Engine e : kEngines) {
        auto m = make(e, 1);
        const uint32_t data_abort_returns[] = {0xE25EF004u};  // subs pc, lr, #4: on past the access
        put(*m, kVectors + 0x10, data_abort_returns);
        put(*m, kCode0, mp::neon_structures_and_float);
        const uint32_t words[] = {0x100, 0x101, 0x102, 0x103, 0x104, 0x105, 0x106, 0x107};
        put(*m, kData, words);
        const uint32_t pair[] = {0xA0, 0xA1, 0xA2, 0xA3};
        put(*m, kData + 0x200, pair);
        CpuState& s = m->core(0).state;
        s.cp15.cpacr = 0x00F00000;
        s.fpexc = kFpexcEn;
        s.r[6] = kData;
        s.r[7] = kData + 0x100;
        s.r[2] = 3;
        s.r[3] = kData + 0x200;
        s.r[4] = kData + 0x304;
        s.d[4] = 0x0807060504030201ull;
        s.d[8] = 0x5555555555555555ull;
        s.d[18] = 0x3F80000000000001ull;  // q9 = {denormal, 1.0, signalling NaN, 2.0}
        s.d[19] = 0x400000007F800001ull;
        s.d[20] = 0x3F8000003F800000ull;  // q10 = {1.0, 1.0, 1.0, denormal}
        s.d[21] = 0x000000013F800000ull;
        s.d[23] = 0x4040000000800000ull;  // {the smallest normal, 3.0} * {0.5, 0.5}
        s.d[24] = 0x3F0000003F000000ull;
        m->run_until(500);
        // VLD2 {d0-d3}: structure k of element e of register r goes to d[r + 2k]
        CHECK_EQ(s.d[0], 0x0000010200000100ull);
        CHECK_EQ(s.d[1], 0x0000010600000104ull);
        CHECK_EQ(s.d[2], 0x0000010300000101ull);
        CHECK_EQ(s.d[3], 0x0000010700000105ull);
        CHECK_EQ(s.r[0], kData + 32);
        CHECK_EQ(word(*m, kData + 0x100), 0x04030201u);
        CHECK_EQ(word(*m, kData + 0x104), 0x08070605u);
        CHECK_EQ(s.r[1], kData + 0x103);
        CHECK_EQ(s.d[6], 0x000000A1000000A0ull);
        CHECK_EQ(s.d[7], 0x000000A3000000A2ull);
        CHECK_EQ(s.d[8], 0x5555555555555555ull);  // misaligned for :64: faulted, nothing loaded
        CHECK_EQ(s.cp15.dfar, kData + 0x304);
        // denormal inputs are zeros (IDC), a NaN is the default NaN (IOC)
        CHECK_EQ(s.d[16], 0x400000003F800000ull);
        CHECK_EQ(s.d[17], 0x400000007FC00000ull);
        // a tiny product is a zero with Underflow alone
        CHECK_EQ(s.d[22], 0x3FC0000000000000ull);
        CHECK_EQ(s.fpscr, kFpscrIdc | kFpscrIoc | kFpscrUfc);
        CHECK_EQ(s.pc, kCode0 + 0x30);  // asleep after the WFI
    }
}

TEST(device_access_hook_sees_every_access_with_its_core) {
    // what a run-time trace hangs on: each device access, after it happened, with the core that made it
    for (Engine e : kEngines) {
        auto m = make(e, 1);
        auto dev = std::make_shared<Recorder>();
        m->add(dev);
        m->map(kDevice, 0x1000, *dev);
        std::vector<Machine::DeviceAccess> seen;
        m->on_device_access = [&](const Machine::DeviceAccess& a) { seen.push_back(a); };
        put(*m, kCode0, mp::device_access);
        CpuState& s = m->core(0).state;
        s.r[0] = kDevice;
        s.r[1] = 0x11223344;
        s.r[2] = 0x55;
        s.r[3] = 0x6677;
        m->run_until(200);
        CHECK_EQ(seen.size(), dev->log.size());
        CHECK(seen.size() >= 2 && seen[0].write && seen[0].pa == kDevice && seen[0].size == 4 &&
              seen[0].value == 0x11223344 && seen[0].core == 0);
        CHECK(seen.size() >= 4 && !seen[3].write && seen[3].pa == kDevice + 16 && seen[3].value == 0x0A0B0C0Du + 16);
        // and a debugger's physical access is seen too
        uint32_t v = 0;
        CHECK(m->bus_read(kDevice + 8, 4, &v));
        CHECK(!seen.back().write && seen.back().pa == kDevice + 8);
    }
}

// A device where when matters: what it reads as is the time, and an access can raise the interrupt (a read at kClear
// lowers it) or bring its next event close enough to end the slice inside a block.
class Moment final : public sim::common::MmioDevice {
   public:
    static constexpr uint32_t kClear = 0x100;
    static constexpr uint32_t kCounter = 0x200;  // free-running: a machine may read it without asking (so not logged)
    explicit Moment(Machine& m) : MmioDevice("moment", sim::common::Timing::Timed), m_(m) {
    }
    struct Seen {
        uint64_t now, instructions;
        unsigned core;
        uint32_t pc, offset, value;
        unsigned size;
        bool write;
        bool operator==(const Seen&) const = default;
    };
    std::vector<Seen> log;
    uint64_t next_event() const override {
        return next_;
    }
    void sync(uint64_t now) override {
        if (now >= next_) {
            log.push_back({now, 0, 0, 0, ~0u, 0, 0, false});
            next_ = counter_.until = sim::kNever;
        }
    }
    const sim::common::FreeRunningCounter* free_running() const override {
        return &counter_;
    }
    uint32_t read(uint32_t offset, unsigned size) override {
        if (offset == kCounter) {
            return static_cast<uint32_t>(counter_.value + ((host->now() - counter_.base) >> counter_.shift));
        }
        const auto v = static_cast<uint32_t>(host->now() * 0x9E3779B1u >> 3) & (~0u >> (32 - 8 * size));
        note(offset, size, v, false);
        if (offset == kClear) {
            m_.set_irq(0, false);
        }
        return v;
    }
    void write(uint32_t offset, unsigned size, uint32_t value) override {
        note(offset, size, value, true);
        if (log.size() % 7 == 0) {
            m_.set_irq(0, true);
        } else if (log.size() % 11 == 0) {
            next_ = host->now() + log.size() % 4;
            counter_ = {kCounter, 1, counter_.value + 1000, host->now(), next_};
        }
    }

   private:
    void note(uint32_t offset, unsigned size, uint32_t value, bool write) {
        const unsigned core = host->requester();
        const CpuState& s = m_.core(core).state;
        log.push_back({host->now(), s.instructions, core, s.pc, offset, value, size, write});
    }
    Machine& m_;
    uint64_t next_ = sim::kNever;
    sim::common::FreeRunningCounter counter_{kCounter, 1, 5, 0, sim::kNever};
};

TEST(device_sees_the_same_moment_on_every_engine) {
    static constexpr uint32_t kProgram[] = {
        0xE5904000,  // loop: ldr r4, [r0]
        0xE5804004,  // str r4, [r0, #4]
        0xE4905004,  // ldr r5, [r0], #4
        0xE5E05001,  // strb r5, [r0, #1]!
        0xE1D060F1,  // ldrsh r6, [r0, #1]
        0xE15070D1,  // ldrsb r7, [r0, #-1]
        0xE5A06003,  // str r6, [r0, #3]!
        0xE2400008,  // sub r0, r0, #8
        0xE0888005,  // add r8, r8, r5
        0xE0888006,  // add r8, r8, r6
        0xE0888007,  // add r8, r8, r7
        0xE59B3100,  // ldr r3, [r11, #0x100]
        0xE0888003,  // add r8, r8, r3
        0xE02382E8,  // eor r8, r3, r8, ror #5  (no value read is ever shifted out)
        0xE2599001,  // subs r9, r9, #1
        0x1AFFFFEF,  // bne loop
        0xEAFFFFFE,  // b .
    };
    static constexpr uint32_t kIrq[] = {
        0xE59BA000,  // ldr r10, [r11]
        0xE28CC001,  // add r12, r12, #1
        0xE25EF004,  // subs pc, lr, #4
    };
    std::vector<Moment::Seen> expected;
    CpuState end[2];
    for (Engine e : kEngines) {
        auto m = make(e, 2, 100);
        auto dev = std::make_shared<Moment>(*m);
        m->add(dev);
        m->map(kDevice, 0x1000, *dev);
        put(*m, kCode0, kProgram);
        put(*m, kVectors + 0x18, kIrq);
        put(*m, kCode1, kProgram);
        for (unsigned k = 0; k < 2; ++k) {
            CpuState& s = m->core(k).state;
            s.r[0] = kDevice;
            s.r[9] = 1000;
            s.r[11] = kDevice + Moment::kClear;
        }
        m->core(0).state.cpsr &= ~kCpsrI;
        m->run_until(30000);
        if (e == Engine::Interpreter) {
            expected = dev->log;
            for (unsigned k = 0; k < 2; ++k) {
                end[k] = m->core(k).state;
                CHECK(end[k].r[9] == 0);
            }
            CHECK(end[0].r[12] > 20 && expected.size() > 14000);
            continue;
        }
        CHECK_EQ(dev->log.size(), expected.size());
        for (size_t i = 0; i < std::min(expected.size(), dev->log.size()); ++i) {
            if (!(dev->log[i] == expected[i])) {
                mctest::check(false, std::string(name(e)) + ": access " + std::to_string(i) + " differs");
                break;
            }
        }
        for (unsigned k = 0; k < 2; ++k) {
            const CpuState& s = m->core(k).state;
            CHECK(s.r == end[k].r && s.cycles == end[k].cycles && s.instructions == end[k].instructions);
        }
    }
}

// A free-running counter that jumps at each of its events, so a read that does not see one due is wrong.
class Jumping final : public sim::common::MmioDevice {
   public:
    Jumping() : MmioDevice("jumping", sim::common::Timing::Timed) {
    }
    uint64_t next_event() const override {
        return counter_.until;
    }
    void sync(uint64_t now) override {
        while (now >= counter_.until) {
            counter_ = {0, 1, counter_.value + 100000, counter_.until, counter_.until + 97};
        }
    }
    const sim::common::FreeRunningCounter* free_running() const override {
        return &counter_;
    }
    uint32_t read(uint32_t offset, unsigned) override {
        asked++;
        return offset == 0 ? static_cast<uint32_t>(counter_.value + ((host->now() - counter_.base) >> 1)) : 0;
    }
    void write(uint32_t, unsigned, uint32_t) override {
    }
    unsigned asked = 0;

   private:
    sim::common::FreeRunningCounter counter_{0, 1, 0, 0, 97};
};

TEST(free_running_counter_reads_the_same_on_every_engine) {
    // The load is the last word of its page, so the last of its block, which can then end on the tick of an event.
    static constexpr uint32_t kIntoPage = 0xFF8;
    static constexpr uint32_t kProgram[] = {
        0xE02382E8,  // loop: eor r8, r3, r8, ror #5
        0xE5903000,  // ldr r3, [r0]
        0xE2599001,  // subs r9, r9, #1
        0x1AFFFFFB,  // bne loop
        0xEAFFFFFE,  // b .
    };
    uint32_t expected[2] = {};
    unsigned asked = 0;
    for (Engine e : kEngines) {
        auto m = make(e, 2, 1000);
        auto dev = std::make_shared<Jumping>();
        m->add(dev);
        m->map(kDevice, 0x1000, *dev);
        for (unsigned k = 0; k < 2; ++k) {
            m->core(k).state.pc += kIntoPage;
            put(*m, m->core(k).state.pc, kProgram);
            m->core(k).state.r[0] = kDevice;
            m->core(k).state.r[9] = 5000;
        }
        m->run_until(30000);
        for (unsigned k = 0; k < 2; ++k) {
            CHECK_EQ(m->core(k).state.r[9], 0u);
            if (e == Engine::Interpreter) {
                expected[k] = m->core(k).state.r[8];
            }
            CHECK_EQ(m->core(k).state.r[8], expected[k]);
        }
        if (e == Engine::Interpreter) {
            asked = dev->asked;
        } else if (e == Engine::Jit && sim::armv7::jit::host_supported()) {
#if defined(__x86_64__)
            CHECK(dev->asked < asked / 2);  // most were read without it, or this tests nothing
#endif
        }
    }
    CHECK_EQ(asked, 10000u);
}

TEST(data_watch_stops_after_the_access_that_hits_it) {
    for (Engine e : kEngines) {
        auto m = make(e, 1);
        auto dev = std::make_shared<Recorder>();
        m->add(dev);
        m->map(kDevice, 0x1000, *dev);
        put(*m, kCode0, mp::device_access);
        CpuState& s = m->core(0).state;
        s.r[0] = kDevice;
        s.r[1] = 0x11223344;
        s.r[2] = 0x55;
        s.r[3] = 0x6677;
        std::vector<std::pair<uint32_t, uint8_t>> written, read;
        // bytes 4..11 written: the byte store at 5 stops the run; the halfword at 10 is not reached
        const int w = m->add_data_watch({kDevice + 4, kDevice + 12, false, true, [&](uint32_t va, uint8_t v, bool) {
                                             written.emplace_back(va, v);
                                             return true;
                                         }});
        // bytes 16..19 read, never stopping
        m->add_data_watch({kDevice + 16, kDevice + 20, true, false, [&](uint32_t va, uint8_t v, bool) {
                               read.emplace_back(va, v);
                               return false;
                           }});
        const Stop stop = m->run_until(200);
        CHECK(stop.kind == StopKind::Break);
        CHECK(written.size() == 1 && written[0].first == kDevice + 5 && written[0].second == 0x55);
        CHECK_EQ(dev->log.size(), size_t(2));  // the access that hit it happened; nothing after it
        m->remove_data_watch(w);
        m->run_until(400);
        CHECK_EQ(dev->log.size(), size_t(5));
        // the word at 16, then the halfword at 18, byte by byte, least significant first
        const uint32_t v = 0x0A0B0C0Du + 16, h = 0x0A0B0C0Du + 18;
        CHECK(read.size() == 6 && read[0].first == kDevice + 16 && read[0].second == (v & 0xFF) &&
              read[3].second == (v >> 24) && read[4].first == kDevice + 18 && read[4].second == (h & 0xFF) &&
              read[5].second == ((h >> 8) & 0xFF));
    }
}

TEST(data_watch_sees_ram_the_fast_path_would_skip) {
    // two cores incrementing one counter under a lock: every store to it is seen, whichever core and engine
    for (Engine e : kEngines) {
        auto m = make(e, 2);
        put(*m, kCode0, mp::locked_increment);
        put(*m, kCode1, mp::locked_increment);
        for (unsigned i = 0; i < 2; ++i) {
            CpuState& s = m->core(i).state;
            s.r[0] = kData;
            s.r[1] = kData + 0x100;
            s.r[2] = 500;
        }
        m->run_until(1000);  // the counter's page is in the fast path by now
        unsigned hits = 0;
        m->add_data_watch({kData + 0x100, kData + 0x101, false, true, [&](uint32_t, uint8_t, bool) {
                               ++hits;
                               return false;
                           }});
        const uint32_t before = word(*m, kData + 0x100);
        m->run_until(400'000);
        CHECK_EQ(word(*m, kData + 0x100), 1000u);
        CHECK_EQ(hits, 1000u - before);
    }
}

TEST(unaligned_normal_access_crosses_pages) {
    auto m = make(Engine::Block, 1);
    // MMU on, a flat Normal section over the RAM
    const uint32_t table = 0x40000;
    uint32_t l1 = (3u << 10) | (1u << 3) | (1u << 2) | 2;
    m->load_image(table, reinterpret_cast<const uint8_t*>(&l1), 4);
    CpuState& s = m->core(0).state;
    s.cp15.ttbr0 = table;
    s.cp15.dacr = 1;
    s.cp15.sctlr |= kSctlrM;
    const uint32_t at = 0x1FFE;  // two bytes on each side of a page boundary
    CHECK(m->poke(0, at, 4, 0xA1B2C3D4));
    uint32_t v = 0;
    CHECK(m->peek(0, at, 4, &v));
    CHECK_EQ(v, 0xA1B2C3D4u);
    CHECK_EQ(word(*m, 0x1FFC) >> 16, 0xC3D4u);
    CHECK_EQ(word(*m, 0x2000) & 0xFFFF, 0xA1B2u);
    Core& c = m->core(0);
    uint32_t r = 0;
    CHECK(!c.load(at, 4, &r, false));
    CHECK_EQ(r, 0xA1B2C3D4u);
    CHECK(!c.store(at, 4, 0x01020304, false));
    CHECK_EQ(word(*m, 0x1FFC) >> 16, 0x0304u);
    CHECK_EQ(word(*m, 0x2000) & 0xFFFF, 0x0102u);
}

TEST(hole_is_an_external_abort) {
    auto m = make(Engine::Block, 1);
    Core& c = m->core(0);
    uint32_t v = 0;
    const Fault f = c.load(0x40000000, 4, &v, false);
    CHECK_EQ(unsigned(f.status), unsigned(fs::kExternal));
}

// ------------------------------------------------------------------------------------------ two cores

TEST(lock_holds_across_slices) {
    for (Engine e : kEngines) {
        for (uint64_t quantum : {7u, 31u, 1000u}) {
            auto m = make(e, 2, quantum);
            put(*m, kCode0, mp::locked_increment);
            put(*m, kCode1, mp::locked_increment);
            for (unsigned i = 0; i < 2; ++i) {
                CpuState& s = m->core(i).state;
                s.r[0] = kData;
                s.r[1] = kData + 0x100;
                s.r[2] = 500;
            }
            m->run_until(400'000);
            if (word(*m, kData + 0x100) != 1000) {
                std::fprintf(stderr, "%s, quantum %llu: counter %u\n", name(e), static_cast<unsigned long long>(quantum),
                             word(*m, kData + 0x100));
            }
            CHECK_EQ(word(*m, kData + 0x100), 1000u);
            CHECK_EQ(word(*m, kData), 0u);
            CHECK(m->core(0).waiting && m->core(1).waiting);  // both finished, in their WFI
        }
    }
}

TEST(unlocked_counter_races) {
    // The control for the test above: without the lock, a short slice cuts a read-modify-write and updates are lost.
    // If the cores did not really interleave, this would count every one. (A slice of 3, not 7: the loop is seven
    // instructions, and a slice its own length always cuts it in the same place, between iterations.)
    for (Engine e : kEngines) {
        auto m = make(e, 2, 3);
        put(*m, kCode0, mp::unlocked_increment);
        put(*m, kCode1, mp::unlocked_increment);
        for (unsigned i = 0; i < 2; ++i) {
            m->core(i).state.r[1] = kData + 0x100;
            m->core(i).state.r[2] = 500;
        }
        m->run_until(100'000);
        CHECK(word(*m, kData + 0x100) < 1000u);
        CHECK(word(*m, kData + 0x100) >= 500u);
    }
}

TEST(engines_interleave_identically) {
    auto a = make(Engine::Interpreter, 2, 3);
    auto b = make(Engine::Block, 2, 3);
    for (Machine* m : {a.get(), b.get()}) {
        put(*m, kCode0, mp::unlocked_increment);
        put(*m, kCode1, mp::unlocked_increment);
        for (unsigned i = 0; i < 2; ++i) {
            m->core(i).state.r[1] = kData + 0x100;
            m->core(i).state.r[2] = 500;
        }
        m->run_until(100'000);
    }
    CHECK_EQ(word(*a, kData + 0x100), word(*b, kData + 0x100));
    CHECK_EQ(a->core(1).state.cycles, b->core(1).state.cycles);
}

TEST(wfe_sleeps_until_sev) {
    for (Engine e : kEngines) {
        auto m = make(e, 2);
        put(*m, kCode0, mp::set_flag);
        put(*m, kCode1, mp::wait_for_flag);
        m->core(0).state.r[0] = kData;
        m->core(1).state.r[0] = kData;
        // core 0 is held back (asleep, nothing will wake it) while core 1 goes to sleep on the flag
        m->core(0).waiting = true;
        m->run_until(5'000);
        CHECK(m->core(1).waiting && m->core(1).waiting_for_event);
        const uint64_t asleep = m->core(1).state.instructions;
        m->run_until(50'000);
        CHECK_EQ(m->core(1).state.instructions, asleep);  // asleep: not spinning
        // release core 0: it sets the flag and signals
        m->core(0).waiting = false;
        m->run_until(60'000);
        CHECK_EQ(m->core(1).state.r[9], 9u);
    }
}

TEST(irq_wakes_wfi_and_is_taken) {
    for (Engine e : kEngines) {
        auto m = make(e, 1);
        put(*m, kCode0, mp::sleep_then_count);
        put(*m, kVectors + 0x18, mp::irq_handler_count);
        CpuState& s = m->core(0).state;
        s.cpsr = uint32_t(Mode::Svc);  // IRQs unmasked
        m->run_until(1'000);
        CHECK(m->core(0).waiting);
        CHECK_EQ(s.r[6], 0u);
        m->set_irq(0, true);
        m->run_until(1'000 + 1);
        m->set_irq(0, false);  // the handler would have cleared the source
        m->run_until(3'000);
        CHECK_EQ(s.r[7], 1u);
        CHECK_EQ(s.r[6], 1u);
    }
}

// MSR to the CPSR, which the JIT runs natively when it keeps the mode: the flags, an interrupt mask that is set and
// one that is cleared under a pending IRQ -- taken before the next instruction, chained block or not -- then mode
// changes, which it leaves to the helper, and User mode, which cannot unmask. MRS reads it back.
TEST(msr_masks_and_modes_agree_on_every_engine) {
    for (Engine e : kEngines) {
        auto m = make(e, 1);
        put(*m, kCode0, mp::msr_masks_and_modes);
        put(*m, kVectors + 0x18, mp::irq_handler_masks_return);
        CpuState& s = m->core(0).state;
        s.cpsr = uint32_t(Mode::Svc) | kCpsrI;
        s.banked_sp_lr[size_t(Bank::Usr)][0] = 0x1234;
        m->set_irq(0, true);
        m->run_until(500);
        CHECK_EQ(s.r[1], 2u);
        CHECK_EQ(s.r[2], 2u);
        CHECK_EQ(s.r[7], 2u);  // taken once per pass
        CHECK_EQ(s.r[8], 1u);  // in the second pass, before its add
        CHECK_EQ(s.r[0], 0x20000093u);
        CHECK_EQ(s.r[3], 0x1234u);
        CHECK_EQ(s.r[4], 0x600000DFu);
        CHECK_EQ(s.r[10], 0x600000D0u);
        CHECK_EQ(s.r[7], 2u);
        CHECK(s.pc >= kCode0 + 0x3C);  // in the WFI loop: the pending IRQ keeps waking it
    }
}

TEST(profile_records_coverage_and_indirect_edges_on_every_engine) {
    // The JIT chains blocks where no branch is seen, so a profiled run uses the block engine's loop on every engine:
    // all three must record the same thing. Without the profile's hook the edges and runs below are empty.
    for (Engine e : kEngines) {
        auto m = make(e, 1);
        put(*m, kCode0, mp::indirect_branches);
        put(*m, kCode1, mp::indirect_thumb);
        CpuState& s = m->core(0).state;
        s.cpsr = uint32_t(Mode::Svc) | kCpsrI | kCpsrF;
        s.r[5] = kCode1 | 1;
        s.r[13] = kData + 0x1000;
        Profile p;
        m->set_profile(&p);
        m->run_until(400);
        m->set_profile(nullptr);
        CHECK_EQ(s.r[7], 3u);
        std::ostringstream out;
        p.write(out);
        CHECK_EQ(out.str(), std::string("R\t00001000\t00001018\tarm\n"
                                        "R\t00001020\t00001024\tarm\n"
                                        "R\t0000102c\t00001054\tarm\n"
                                        "R\t00003000\t00003006\tthumb\n"
                                        "R\t0000300a\t0000300c\tthumb\n"  // the WFI sleeps for good
                                        "R\t0000300e\t00003012\tthumb\n"
                                        "E\t00001004\t00001040\tcall\t1\tarm\n"
                                        "E\t0000100c\t00001048\tcall\t1\tarm\n"
                                        "E\t00001014\t00001020\tjump\t1\tarm\n"
                                        "E\t00001038\t0000103c\tjump\t1\tarm\n"  // to the next instruction
                                        "E\t0000103c\t00003001\tjump\t1\tarm\n"
                                        "E\t00003002\t0000300f\tjump\t1\tthumb\n"));
        CHECK_EQ(p.returns(), 2u);  // bx lr, pop {pc}
        CHECK_EQ(p.edge_count(), 6u);
        // the run after detaching records nothing
        p.clear();
        m->run_until(800);
        CHECK_EQ(p.bytes(), 0u);
    }
}

TEST(masked_irq_wakes_wfi_without_being_taken) {
    auto m = make(Engine::Block, 1);
    put(*m, kCode0, mp::sleep_then_count);
    put(*m, kVectors + 0x18, mp::irq_handler_count);
    CpuState& s = m->core(0).state;
    s.cpsr = uint32_t(Mode::Svc) | kCpsrI;
    m->run_until(1'000);
    m->set_irq(0, true);
    m->run_until(2'000);
    CHECK_EQ(s.r[6], 1u);
    CHECK_EQ(s.r[7], 0u);
}

// ------------------------------------------------------------------------------------------------ code

TEST(code_that_rewrites_itself) {
    for (Engine e : kEngines) {
        auto m = make(e, 1);
        put(*m, kCode0, mp::patch_own_code);
        CpuState& s = m->core(0).state;
        s.r[0] = kCode0 + 8;  // `mov r2, #1` ...
        s.r[1] = 0xE3A02007;  // ... becomes `mov r2, #7` after it has run once
        m->run_until(100);
        CHECK_EQ(s.r[3], 2u);
        CHECK_EQ(s.r[2], 7u);
        if (e == Engine::Block) {
            CHECK(m->stats().invalidated >= 1);
        }
    }
}

TEST(remap_drops_decoded_code) {
    auto m = make(Engine::Block, 1);
    uint8_t* other = m->map_ram(0x00200000, 0x1000);
    const uint32_t first[] = {0xE3A02001, 0xEAFFFFFE};   // mov r2, #1; b .
    const uint32_t second[] = {0xE3A02009, 0xEAFFFFFE};  // mov r2, #9; b .
    put(*m, kCode0, first);
    std::memcpy(other, second, sizeof second);
    m->run_until(10);
    CHECK_EQ(m->core(0).state.r[2], 1u);
    // the page at kCode0 is now the other memory: the same address, different code
    m->map_alias(kCode0 & ~0xFFFu, 0x1000, other);
    m->core(0).state.pc = kCode0 & ~0xFFFu;
    m->run_until(20);
    CHECK_EQ(m->core(0).state.r[2], 9u);
}

// The JIT leaves a comparison's flags where the host has them, for the branch after it. What stands between the two may
// change the host's and not the guest's.
TEST(flags_outlive_what_leaves_them_alone_on_every_engine) {
    constexpr uint32_t kCmp = 0xE1500001, kTst = 0xE1100001;  // of r0 and r1
    constexpr uint32_t kBetween[] = {
        0xE2866001,  // add r6, r6, #1
        0xE2822001,  // add r2, r2, #1
        0xE0426003,  // sub r6, r2, r3
        0xE0022003,  // and r2, r2, r3
        0xE0266002,  // eor r6, r6, r2
        0xE1E02003,  // mvn r2, r3
        0xE1A02182,  // lsl r2, r2, #3
        0xE1A06332,  // lsr r6, r2, r3
        0xE1A02352,  // asr r2, r2, r3
        0xE1A06372,  // ror r6, r2, r3
        0xE0020392,  // mul r2, r2, r3
        0xE0266392,  // mla r6, r2, r3, r6
        0xE0862392,  // umull r2, r6, r2, r3
        0xE16F2F12,  // clz r2, r2
        0xE6FF2F32,  // rbit r2, r2
        0xE1032052,  // qadd r2, r2, r3
        0xE6A62013,  // ssat r2, #7, r3
        0xE0A22003,  // adc r2, r2, r3
        0x12866001,  // addne r6, r6, #1
        0xB0422003,  // sublt r2, r2, r3
        0xE5942000,  // ldr r2, [r4]
        0xE5A42004,  // str r2, [r4, #4]!
        0xE6522F93,  // uadd8 r2, r2, r3
        0xE6822FB3,  // sel r2, r2, r3
    };
    constexpr uint32_t kCompared[][2] = {{0, 0}, {1, 2}, {2, 1}, {0x80000000, 1}, {0x7FFFFFFF, 0xFFFFFFFF}};
    for (const uint32_t compare : {kCmp, kTst}) {
        for (const uint32_t between : kBetween) {
            const uint32_t prog[] = {
                0xE594C000,  // ldr r12, [r4]: the pages in the JIT's software TLB, or its helper does the transfer
                0xE584C004,  // str r12, [r4, #4]
                compare,
                between,
                0x12888001,  // addne r8, r8, #1
                0x22888002,  // addhs r8, r8, #2
                0x42888004,  // addmi r8, r8, #4
                0x62888008,  // addvs r8, r8, #8
                0xC2888010,  // addgt r8, r8, #16
                0x82888020,  // addhi r8, r8, #32
                0xE320F003,  // wfi
            };
            for (const auto& [a, b] : kCompared) {
                std::array<uint32_t, 16> expected{};
                uint32_t flags = 0;
                for (Engine e : kEngines) {
                    auto m = make(e, 1);
                    put(*m, kCode0, prog);
                    CpuState& s = m->core(0).state;
                    s.r = {a, b, 0x89ABCDEF, 0xFFFFFFE5, kData};
                    m->run_until(100);
                    if (e == Engine::Interpreter) {
                        expected = s.r;
                        flags = s.cpsr;
                    }
                    CHECK(s.r == expected);
                    CHECK_EQ(s.cpsr, flags);
                }
            }
        }
    }
}

TEST(pc_is_stored_to_a_device) {
    for (Engine e : kEngines) {
        auto m = make(e, 1);
        auto dev = std::make_shared<Recorder>();
        m->add(dev);
        m->map(kDevice, 0x1000, *dev);
        const uint32_t prog[] = {0xE580F000, 0xE320F003};  // str pc, [r0]; wfi
        put(*m, kCode0, prog);
        m->core(0).state.r[0] = kDevice;
        m->run_until(100);
        CHECK_EQ(dev->log.size(), size_t(1));
        CHECK(dev->log.at(0).write);
        CHECK_EQ(dev->log.at(0).value, kCode0 + 8);
    }
}

// The index is a register that is loaded: it is needed as it was.
TEST(ldrd_steps_by_a_register_it_loads) {
    for (Engine e : kEngines) {
        for (const auto& [insn, rt] : {std::pair{0xE08860D6u, 6u}, std::pair{0xE08820D2u, 2u}}) {
            auto m = make(e, 1);
            // ldr r9, [r8], for the JIT's software TLB; ldrd rt, rt + 1, [r8], rt; wfi
            const uint32_t prog[] = {0xE5989000, insn, 0xE320F003};
            put(*m, kCode0, prog);
            const uint32_t data[] = {0x11111111, 0x22222222};
            put(*m, kData, data);
            CpuState& s = m->core(0).state;
            s.r[8] = kData;
            s.r[rt] = 0x40;
            m->run_until(100);
            CHECK_EQ(s.r[rt], 0x11111111u);
            CHECK_EQ(s.r[rt + 1], 0x22222222u);
            CHECK_EQ(s.r[8], kData + 0x40);
        }
    }
}

TEST(vswp_loses_neither_register) {
    for (Engine e : kEngines) {
        auto m = make(e, 1);
        const uint32_t prog[] = {0xF3B20042, 0xF3B24005, 0xE320F003};  // vswp q0, q1; vswp d4, d5; wfi
        put(*m, kCode0, prog);
        CpuState& s = m->core(0).state;
        s.cp15.cpacr = 0x00F00000;
        s.fpexc = kFpexcEn;
        for (unsigned n = 0; n < 6; n++) {
            s.d[n] = 0x0101010101010101ull * (n + 1);
        }
        m->run_until(100);
        constexpr unsigned kFrom[] = {2, 3, 0, 1, 5, 4};
        for (unsigned n = 0; n < 6; n++) {
            CHECK_EQ(s.d[n], 0x0101010101010101ull * (kFrom[n] + 1));
        }
    }
}

// ------------------------------------------------------------------------------------------------ time

TEST(device_event_ends_the_slice_on_time) {
    for (Engine e : kEngines) {
        auto m = make(e, 2, 1000);
        auto t = std::make_shared<Ticker>(sim::kNever);
        m->add(t);
        m->map(kDevice, 0x1000, *t);
        const uint32_t prog[] = {0xE5801000, 0xEAFFFFFE};  // str r1, [r0]; b .
        put(*m, kCode0, prog);
        put(*m, kCode1, prog);
        m->core(0).state.r[0] = kDevice;
        m->core(0).state.r[1] = 123;     // an event 123 ticks after the store
        m->core(1).state.r[0] = kData;   // core 1 stores to memory
        m->run_until(10'000);
        CHECK_EQ(t->synced.size(), size_t(1));
        // the store ran at cycle 1, so the event is due at 124, and is synced exactly then
        CHECK_EQ(t->synced.at(0), 124u);
    }
}

TEST(snapshot_restores_two_cores) {
    auto m = make(Engine::Block, 2, 31);
    put(*m, kCode0, mp::locked_increment);
    put(*m, kCode1, mp::locked_increment);
    for (unsigned i = 0; i < 2; ++i) {
        CpuState& s = m->core(i).state;
        s.r[0] = kData;
        s.r[1] = kData + 0x100;
        s.r[2] = 500;
    }
    m->run_until(5'000);
    const Machine::Snapshot snap = m->snapshot();
    m->run_until(400'000);
    const uint32_t counter = word(*m, kData + 0x100);
    const uint64_t cycles = m->core(1).state.cycles;
    m->restore(snap);
    CHECK(word(*m, kData + 0x100) < counter);
    m->run_until(400'000);
    CHECK_EQ(word(*m, kData + 0x100), counter);
    CHECK_EQ(m->core(1).state.cycles, cycles);
}

}  // namespace
