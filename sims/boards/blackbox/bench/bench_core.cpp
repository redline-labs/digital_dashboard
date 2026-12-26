// blackbox_bench: the engines on the real firmware, sent a target 100 times a second; reports wall time, simulated cycles
// per second and what the JIT did.
//
//   blackbox_bench --dump DIR [--seconds S] [--engine interp|block|jit|all] [--repeat N]
#include <chrono>
#include <cstdio>
#include <string>

#include <spdlog/spdlog.h>

#include "blackbox/top/served.h"
#include "c166/jit.h"

using namespace sim;

namespace {
struct World final : common::CanNode {
    uint64_t frames = 0;
    bool receive(const common::CanFrame&, const common::CanNode&, uint64_t) override {
        frames++;
        return true;
    }
};
}  // namespace

int main(int argc, char** argv) {
    spdlog::set_level(spdlog::level::warn);
    double seconds = 60;
    std::string engine = "all";
    int repeat = 3;
    std::string dump;
    for (int k = 1; k + 1 < argc; k += 2) {
        const std::string a = argv[k];
        if (a == "--seconds") {
            seconds = std::stod(argv[k + 1]);
        } else if (a == "--engine") {
            engine = argv[k + 1];
        } else if (a == "--repeat") {
            repeat = std::stoi(argv[k + 1]);
        } else if (a == "--dump") {
            dump = argv[k + 1];
        }
    }
    if (dump.empty()) {
        std::fprintf(stderr, "blackbox_bench: --dump is required\n");
        return 2;
    }
    for (const char* name : {"interp", "block", "jit"}) {
        if (engine != "all" && engine != name) {
            continue;
        }
        double best = 1e9;
        std::string detail;
        uint64_t cycles = 0;
        for (int r = 0; r < repeat; r++) {
            const auto box = blackbox::make_blackbox({.dump = dump, .engine = c166::parse_engine(name).value()});
            World world;
            box->can_bus.attach(world);
            c166::Machine& m = box->m();
            common::CanFrame target;
            target.id = 0x110;
            target.len = 8;
            const auto start = std::chrono::steady_clock::now();
            // 10 ms at a time, about what serve does
            const auto steps = uint64_t(seconds * 100);
            for (uint64_t k = 0; k < steps; k++) {
                target.data[1] = uint8_t(k);
                box->can_bus.send(world, target, m.now());
                m.run_until((k + 1) * (blackbox::kClockHz / 100));
            }
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            if (wall < best) {
                best = wall;
                cycles = m.now();
                detail = "  " + std::to_string(world.frames) + " frames, " + std::to_string(m.interrupts_taken()) +
                         " interrupts, " + std::to_string(m.pec_transfers()) + " PEC";
                if (const auto* jit = m.jit()) {
                    const auto& st = jit->stats;
                    detail += "; " + std::to_string(st.traces) + " traces (" + std::to_string(st.code_bytes / 1024) + " KB), " +
                              std::to_string(st.entries) + " entries, " + std::to_string(st.bails) + " bails, " +
                              std::to_string(st.interpreted) + " interpreted";
                }
            }
        }
        std::printf("%-7s %7.3f s for %.0f s simulated: %7.1f M cycles/s, %6.1fx real time%s\n", name, best, seconds,
                    double(cycles) / best / 1e6, seconds / best, detail.c_str());
    }
    return 0;
}
