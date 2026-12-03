// The vendor's firmware on the JIT against the block engine: from power-on into the application's initialisation on
// both cores, every core register, the counts and the application's memory must be the same at each checkpoint. The
// engine diff holds the JIT to the interpreter on random programs; this holds it on the code it exists to run --
// eCos's scheduler, the spinlocks between the cores, the monitor inflating the image it then jumps to. Skipped
// without BD992_TIMG.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <vector>

#include "armv7/jit.h"
#include "bd992/board/bd992.h"
#include "mctest/test.h"

using namespace sim;

namespace {

std::unique_ptr<bd992::Board> booted(armv7::Engine engine, const std::vector<uint8_t>& file) {
    bd992::BoardConfig cfg;
    cfg.engine = engine;
    auto b = std::make_unique<bd992::Board>(cfg);
    b->install(file);
    CHECK(b->power_on().error == zynq7000::boot::Error::None);
    return b;
}

// FNV-1a over [pa, pa + size) of DDR (pages never touched read as zero on both)
uint64_t memory_hash(bd992::Board& b, uint32_t pa, uint32_t size) {
    uint64_t h = 1469598103934665603ull;
    for (uint32_t at = pa; at < pa + size; at += 0x1000) {
        const uint8_t* p = b.soc.machine.host(at);
        for (uint32_t k = 0; k < 0x1000; ++k) {
            h = (h ^ (p ? p[k] : 0)) * 1099511628211ull;
        }
    }
    return h;
}

}  // namespace

TEST(bd992_jit_runs_the_firmware_as_the_block_engine_does) {
    const char* path = std::getenv("BD992_TIMG");
    if (!path || !*path) {
        mctest::skip("BD992_TIMG not set");
        return;
    }
    if (!armv7::jit::host_supported()) {
        mctest::skip("no JIT on this host");
        return;
    }
    std::ifstream in(path, std::ios::binary);
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), {});
    auto block = booted(armv7::Engine::Block, file);
    auto jit = booted(armv7::Engine::Jit, file);
    // the boot monitor, the jump to the application, its first threads on both cores
    for (double t : {0.25, 0.5, 1.0, 2.0, 3.0}) {
        const uint64_t until = uint64_t(t * double(bd992::kCoreHz));
        block->soc.machine.run_until(until);
        jit->soc.machine.run_until(until);
        for (unsigned c = 0; c < zynq7000::kCores; ++c) {
            const armv7::CpuState& x = block->soc.machine.core(c).state;
            const armv7::CpuState& y = jit->soc.machine.core(c).state;
            const bool same = x.r == y.r && x.pc == y.pc && x.cpsr == y.cpsr && x.cycles == y.cycles &&
                              x.instructions == y.instructions && x.d == y.d && x.fpscr == y.fpscr &&
                              x.banked_sp_lr == y.banked_sp_lr;
            if (!same) {
                std::fprintf(stderr, "t=%.2f core %u: block pc 0x%08x cycles %llu, jit pc 0x%08x cycles %llu\n", t, c,
                             x.pc, static_cast<unsigned long long>(x.cycles), y.pc,
                             static_cast<unsigned long long>(y.cycles));
            }
            CHECK(same);
        }
        CHECK_EQ(memory_hash(*block, bd992::kAppBase, 16u << 20), memory_hash(*jit, bd992::kAppBase, 16u << 20));
    }
    const auto* js = jit->soc.machine.jit_stats();
    CHECK(js != nullptr && js->blocks_run > 1000000);
}
