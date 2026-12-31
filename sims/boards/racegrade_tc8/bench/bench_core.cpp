// racegrade_tc8_bench: the engines on the real firmware. The TC8 runs from power-on with its temperatures changing, a
// slice at a time as serve does, for `--seconds` of simulated time; reports wall time, simulated cycles per second,
// and what the JIT did.
//
//   racegrade_tc8_bench --flash FILE [--seconds S] [--engine interp|block|jit|all] [--repeat N]
#include <chrono>
#include <cstdio>
#include <string>

#include <spdlog/spdlog.h>

#include "racegrade_tc8/top/spec.h"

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
    double seconds = 30;
    std::string engine = "all";
    int repeat = 3;
    std::string flash;
    for (int k = 1; k + 1 < argc; k += 2) {
        const std::string a = argv[k];
        if (a == "--seconds") {
            seconds = std::stod(argv[k + 1]);
        } else if (a == "--engine") {
            engine = argv[k + 1];
        } else if (a == "--repeat") {
            repeat = std::stoi(argv[k + 1]);
        } else if (a == "--flash") {
            flash = argv[k + 1];
        }
    }
    if (flash.empty()) {
        std::fprintf(stderr, "racegrade_tc8_bench: --flash is required\n");
        return 2;
    }

    for (const char* name : {"interp", "block", "jit"}) {
        if (engine != "all" && engine != name) {
            continue;
        }
        double best = 1e9;
        uint64_t cycles = 0;
        std::string detail;
        for (int r = 0; r < repeat; r++) {
            const auto tc8 = racegrade_tc8::make_tc8({.flash = flash, .engine = hcs12::parse_engine(name).value()});
            World world;
            tc8->can_bus.attach(world);
            hcs12::Machine& m = tc8->m();
            const auto start = std::chrono::steady_clock::now();
            const auto slices = uint64_t(seconds * 100);
            for (uint64_t k = 0; k < slices; k++) {
                tc8->inputs->celsius[k % racegrade_tc8::kThermocouples] = double(k * 7 % 1000);
                m.run_until((k + 1) * m.hz() / 100);
            }
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            if (wall < best) {
                best = wall;
                cycles = m.cpu.cycles;
                detail = std::to_string(world.frames) + " frames";
                if (const auto* jit = m.jit()) {
                    const auto& s = jit->stats;
                    detail += "; " + std::to_string(s.blocks) + " blocks (" + std::to_string(s.code_bytes / 1024) + " KB), " +
                              std::to_string(s.entries) + " entries, " + std::to_string(s.steps) + " steps, " +
                              std::to_string(s.interpreted) + " interpreted";
                }
            }
        }
        std::printf("%-7s %7.3f s for %.0f s simulated: %7.1f M cycles/s, %6.1fx real time  %s\n", name, best, seconds,
                    double(cycles) / best / 1e6, seconds / best, detail.c_str());
    }
    return 0;
}
