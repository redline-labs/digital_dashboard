// The QSPI under a program: what an access to it costs, and the loop that polls its status.
#include <cstdint>
#include <memory>
#include <vector>

#include "mcore/assembler.h"
#include "mcore/cache.h"
#include "qspi_bench.h"

using namespace sim;
using namespace sim::sc560002;
using namespace sim::sc560002::test;
using namespace sim::mcore::encode;
using common::Engine;

namespace {

constexpr uint32_t kCode = 0x1000;
constexpr uint32_t kSupervisor = 0x8000'0000;
constexpr uint32_t kCacheOn = 0xFF27;

struct ProgramBench {
    Machine m;
    std::shared_ptr<Qspi> qspi = std::make_shared<Qspi>();
    std::shared_ptr<RecordingChip> latch = std::make_shared<RecordingChip>();

    ProgramBench(Engine engine, const std::vector<uint16_t>& program)
        : m(MachineConfig{.code_size = 0x1'0000, .engine = engine}) {
        std::vector<uint8_t> flash(0x1'0000);
        uint32_t at = kCode;
        for (const uint16_t word : program) {
            flash[at++] = uint8_t(word >> 8);
            flash[at++] = uint8_t(word);
        }
        m.mem.add_rom(0, flash, "flash");
        m.mem.add_ram(0x40'0000, 0x1'0000, "ram");
        m.set_code(flash);
        qspi->attach(4, latch);
        m.add(qspi, Qspi::placement(map::kQspi));
        m.cpu.write_psr(kSupervisor);
        m.cpu.pc = kCode;
    }
};

// The cycles 64 accesses in a row take, at `address`, beyond 64 at a plain register of the same module.
int64_t extra_cycles(uint16_t access, uint32_t address, bool cached) {
    const auto cycles_at = [&](uint32_t to) {
        std::vector<uint16_t> program(64, access);
        program.push_back(br(0, 0));
        ProgramBench b(Engine::Interpreter, program);
        if (cached) {
            b.m.cost.write_control(kCacheOn);
        }
        b.m.cpu.r[4] = to;
        for (int i = 0; i < 64; i++) {
            bool executed = false;
            b.m.step_instruction(kNever, executed);
            CHECK(executed);
        }
        return int64_t(b.m.cpu.cycles);
    };
    return cycles_at(address) - cycles_at(map::kQspi);
}

}  // namespace

// A cycle more for each access to the three RAMs, read or write, at any width, the code cached or not.
TEST(qspi_ram_access_costs_a_cycle_more_than_a_register) {
    constexpr uint16_t kAccesses[] = {ld(7, 4, 0), ldh(7, 4, 0), ldb(7, 4, 0), st(7, 4, 0), sth(7, 4, 0), stb(7, 4, 0)};
    for (const bool cached : {false, true}) {
        for (const uint16_t access : kAccesses) {
            CHECK_EQ(extra_cycles(access, map::kQspi + 0x04, cached), 0);
            for (const uint32_t ram : {kTransmitRam, kReceiveRam, kCommandRam, kCommandRam + 0x7C}) {
                CHECK_EQ(extra_cycles(access, ram, cached), 64);
            }
        }
    }
}

// A loop that waits for done leaves at the same cycle on every engine, though the fast ones skip passes.
TEST(qspi_poll_loop_ends_at_the_same_time_on_every_engine) {
    const std::vector<uint16_t> program = {
        sth(8, 4, 8), ldh(7, 4, 0x10), bgeni(11, 9), tst(7, 11), bf(8, 2), sth(7, 9, 0), br(0, 0),
    };
    const auto run = [&](Engine engine) {
        auto b = std::make_unique<ProgramBench>(engine, program);
        b->m.mem.write(kModuleControl, 2, kModuleRuns);
        b->m.mem.write(kBaud, 2, 20);
        b->m.mem.write(kPointers, 2, 31);
        for (unsigned i = 0; i < 32; i++) {
            b->m.mem.write(kCommandRam + 4 * i, 4, command(4, 16, i != 31) | 0x0200'0000);
        }
        b->m.cpu.r[4] = map::kQspi;
        b->m.cpu.r[8] = kStart;
        b->m.cpu.r[9] = 0x40'0000;
        return b;
    };
    std::vector<uint64_t> left;
    for (const Engine engine : {Engine::Interpreter, Engine::Block, Engine::Jit}) {
        const auto b = run(engine);
        b->m.on_data(0x40'0000, 0x40'0002, mcore::access::kWrite, [&](Machine& m, const Machine::DataAccess&) {
            left.push_back(m.cpu.cycles);
        });
        b->m.run_until(1'000'000);
        CHECK_EQ(b->m.mem.read(0x40'0000, 2), 0x831Fu);
        CHECK_EQ(b->latch->transactions.size(), 1u);
        CHECK_EQ(engine == Engine::Interpreter, b->m.skipped_passes() == 0);
    }
    CHECK_EQ(left.size(), 3u);
    CHECK_EQ(left.at(0), left.at(1));
    CHECK_EQ(left.at(0), left.at(2));
    CHECK(left.at(0) > 32 * 33 * 80);
}
