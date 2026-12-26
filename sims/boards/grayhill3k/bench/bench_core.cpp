// grayhill3k_bench: the engines on the real firmware. The keypad boots, is taken to operational and then lit, pressed
// and asked over SDO at a fixed rhythm for `--seconds` of simulated time; reports wall time, simulated
// cycles per second, and what the JIT did.
//
//   grayhill3k_bench --flash FILE --eeprom FILE [--seconds S] [--engine interp|block|jit|all] [--repeat N]
#include <chrono>
#include <cstdio>
#include <string>

#include <spdlog/spdlog.h>

#include "avr/jit.h"
#include "grayhill3k/top/served.h"

using namespace sim;

namespace {

struct World final : common::CanNode {
    uint64_t frames = 0;
    bool receive(const common::CanFrame&, const common::CanNode&, uint64_t) override {
        frames++;
        return true;
    }
};

common::CanFrame frame(uint32_t id, std::initializer_list<uint8_t> data) {
    common::CanFrame f;
    f.id = id;
    f.len = uint8_t(data.size());
    std::copy(data.begin(), data.end(), f.data.begin());
    return f;
}

}  // namespace

int main(int argc, char** argv) {
    spdlog::set_level(spdlog::level::warn);
    double seconds = 60;
    std::string engine = "all";
    int repeat = 3;
    std::string flash;
    std::string eeprom;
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
        } else if (a == "--eeprom") {
            eeprom = argv[k + 1];
        }
    }
    if (flash.empty() || eeprom.empty()) {
        std::fprintf(stderr, "grayhill3k_bench: --flash and --eeprom are required\n");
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
            grayhill3k::KeypadOptions options;
            options.flash = flash;
            options.eeprom = eeprom;
            options.engine = avr::parse_engine(name).value();
            const auto keypad = grayhill3k::make_keypad(options);
            World world;
            keypad->can_bus.attach(world);
            avr::Machine& m = keypad->m();
            const auto start = std::chrono::steady_clock::now();
            // 10 ms at a time, about what serve does
            const uint64_t step = grayhill3k::kClockHz / 100;
            const auto steps = uint64_t(seconds * 100);
            for (uint64_t k = 0; k < steps; k++) {
                if (k == 20) {
                    keypad->can_bus.send(world, frame(0x000, {0x01, 0x00}), m.now());
                }
                if (k % 10 == 5) {
                    keypad->can_bus.send(world, frame(0x20A, {uint8_t(k), uint8_t(k >> 8), 0x49, 0x92, 0x24, 0}), m.now());
                }
                if (k % 50 == 7) {
                    keypad->panel->set_key(k / 100 % 15, k % 100 == 7);
                }
                if (k % 100 == 60) {
                    keypad->can_bus.send(world, frame(0x60A, {0x40, 0x00, 0x10, 0, 0, 0, 0, 0}), m.now());
                }
                m.run_until((k + 1) * step);
            }
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            if (wall < best) {
                best = wall;
                cycles = m.now();
                detail = "  " + std::to_string(world.frames) + " frames";
                if (const auto* jit = m.jit()) {
                    const auto& st = jit->stats;
                    char text[160];
                    std::snprintf(text, sizeof text, "; %llu traces (%llu KB), %llu entries, %llu bails, %llu interpreted",
                                  static_cast<unsigned long long>(st.traces),
                                  static_cast<unsigned long long>(st.code_bytes / 1024),
                                  static_cast<unsigned long long>(st.entries), static_cast<unsigned long long>(st.bails),
                                  static_cast<unsigned long long>(st.interpreted));
                    detail += text;
                }
            }
        }
        std::printf("%-7s %7.3f s for %.0f s simulated: %7.1f M cycles/s, %6.1fx real time%s\n", name, best, seconds,
                    double(cycles) / best / 1e6, seconds / best, detail.c_str());
    }
    return 0;
}
