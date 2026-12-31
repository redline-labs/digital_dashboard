// hcs12_engine_diff: random CPU12 programs on the interpreter and on another engine, compared after every slice: the
// registers, the cycles, memory, and each access to a device with the cycle it was at. The environment is the tests'
// (tests/flat_env.h): RAM, flash that takes no write, a window of registers in the middle of the RAM of which one raises an
// interrupt and one moves the limit, and code in both RAM and flash.
//
// `recorded` is the block engine telling a recorder. `broken` runs each ADD as an ADC. The options: common/engine_diff.h.
#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "../tests/flat_env.h"
#include "common/engine_diff.h"
#include "hcs12/disasm.h"
#include "hcs12/jit/jit_engine.h"
#include "hcs12/recorder.h"

using namespace sim;
using namespace sim::hcs12;
using hcs12::test::FlatEnv;

namespace {

std::string state_text(std::string_view name, const CpuState& s) {
    return std::format("  {:<6} pc={:04X} d={:04X} x={:04X} y={:04X} sp={:04X} ccr={:02X} cycles={}{}{}\n", name, s.pc, s.d, s.x, s.y,
                       s.sp, s.ccr, s.cycles, s.irq_inhibit ? " inhibit" : "", s.stacked ? " stacked" : "");
}

// Opcodes a program is made of more often than chance has them: those that run on, with operands that stay in memory.
constexpr std::array<uint8_t, 98> kCommon{
    0x86, 0xC6, 0xCC, 0xCE, 0xCD, 0x96, 0xD6, 0xDC, 0xDE, 0xDD, 0xA6, 0xE6, 0xEC, 0xEE, 0xED, 0x5A, 0x5B, 0x5C, 0x5D, 0x5E,
    0x6A, 0x6B, 0x6C, 0x6D, 0x6E, 0x8B, 0xCB, 0xAB, 0xEB, 0x89, 0xC9, 0xA9, 0x80, 0xC0, 0xA0, 0xE0, 0x82, 0xC2, 0x81, 0xC1,
    0xA1, 0xE1, 0x83, 0xC3, 0xA3, 0xE3, 0x8C, 0x8D, 0x8E, 0xAC, 0xAD, 0xAE, 0x84, 0xC4, 0xA4, 0x8A, 0xCA, 0x88, 0xC8, 0x85,
    0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x50, 0x53, 0x55, 0x59, 0x62, 0x63, 0x65, 0x69, 0x08, 0x09,
    0x02, 0x03, 0x12, 0x13, 0x18, 0x18, 0xB7, 0xB7, 0x1A, 0x19, 0x0C, 0x0D, 0x3B, 0x3A, 0x24, 0x27, 0x0B, 0x0B};

std::optional<std::string> run_case(const common::EngineDiffCase& c, common::EngineDiffTotals& totals) {
    std::mt19937_64 rng(c.seed);
    auto a = std::make_unique<FlatEnv>();
    for (uint8_t& b : a->flat->bytes) {
        b = uint8_t(rng());
    }
    const auto code = uint16_t(rng() % 4 == 0 ? 0x1000 + (rng() & 0x1FF) : 0x9000 + (rng() & 0x3FF));
    for (unsigned k = 0; k < 160; k++) {
        if (rng() % 3 != 0) {
            a->flat->bytes[code + k] = kCommon[rng() % kCommon.size()];
        }
    }
    // a program's own shape: short branches back and forth, calls to its beginning, addresses in the device window
    for (unsigned k = 0; k + 4 < 160; k += 5 + unsigned(rng() % 12)) {
        const uint16_t at = uint16_t(code + k);
        switch (rng() % 8) {
            case 0: a->load(at, {uint8_t(0x20 + rng() % 16), uint8_t(rng() % 40)}); break;
            case 1: a->load(at, {uint8_t(0x22 + rng() % 14), uint8_t(-int(rng() % 40))}); break;
            case 2: a->load(at, {0x16, uint8_t(code >> 8), uint8_t(code + rng() % 8)}); break;
            case 3: a->load(at, {0xCE, 0x20, uint8_t(rng())}); break;
            case 4: a->load(at, {0xCD, 0x04, uint8_t(rng())}); break;
            case 5: a->load(at, {0x7A, 0x04, uint8_t(rng() % 4)}); break;
            case 6: a->load(at, {0x04, uint8_t(rng() & 0x37), uint8_t(rng() % 30)}); break;
            default: a->load(at, {0x10, uint8_t(rng())}); break;
        }
    }
    a->word(0xFFF2, uint16_t(code + 8));
    a->word(0xFFF6, uint16_t(code + 11));
    a->word(0xFFF8, uint16_t(code + 3));

    auto b = std::make_unique<FlatEnv>();
    *b->flat = *a->flat;
    DecodeCache decoded;
    std::optional<Recorder> recorder;
    if (c.engine == "recorded") {
        recorder.emplace(uint16_t{0x3800});
    }
    std::unique_ptr<hcs12::jit::JitCache> jit;
    if (c.engine == "jit") {
        jit = std::make_unique<hcs12::jit::JitCache>(decoded, size_t{4} << 20);
    }

    CpuState sa;
    sa.d = uint16_t(rng());
    sa.x = uint16_t(rng() % 4 == 0 ? rng() : 0x2000 + (rng() & 0x3FF));
    sa.y = uint16_t(rng() % 4 == 0 ? rng() : 0x2000 + (rng() & 0x3FF));
    sa.sp = uint16_t(rng() % 8 == 0 ? rng() : 0x3000 + (rng() & 0x3FF));
    sa.pc = code;
    sa.ccr = uint8_t(rng());
    CpuState sb = sa;
    a->cpu = &sa;
    b->cpu = &sb;

    for (uint64_t k = 0; k < c.slices; k++) {
        const uint64_t limit = sa.cycles + 1 + rng() % 400;
        a->limit = b->limit = limit;
        const Stop ra = interpret(sa, *a);
        Stop rb;
        if (c.engine == "block") {
            rb = run_blocks(sb, *b, decoded);
        } else if (c.engine == "jit") {
            rb = hcs12::jit::run_jit(sb, *b, decoded, *jit);
        } else if (recorder) {
            rb = run_recorded(sb, *b, decoded, *recorder);
        } else {
            rb = run_core(sb, *b, [&b](uint16_t pc) {
                Insn in = decode(pc, [&b](uint16_t x) { return b->fetch(x); });
                if (in.op == Op::Add) {
                    in.op = Op::Adc;
                }
                return in;
            });
        }
        // (the JIT's own byte is not part of it)
        const bool same_memory = a->flat->bytes == b->flat->bytes;
        if (ra.kind != rb.kind || ra.pc != rb.pc || !(sa == sb) || a->accesses != b->accesses || a->irq != b->irq ||
            a->ppage != b->ppage || a->backgrounds != b->backgrounds || !same_memory) {
            std::string out = std::format("slice {} (stop {} vs {}), accesses {}, irq {:04X} vs {:04X}\n", k, int(ra.kind), int(rb.kind),
                                          a->accesses == b->accesses ? "same" : "differ", a->irq, b->irq) +
                              state_text("interp", sa) + state_text(c.engine, sb);
            for (uint32_t x = 0; x < 0x10000 && !same_memory; x++) {
                if (a->flat->bytes[x] != b->flat->bytes[x]) {
                    out += std::format("  memory ${:04X}: {:02X} vs {:02X}\n", x, a->flat->bytes[x], b->flat->bytes[x]);
                    break;
                }
            }
            return out;
        }
        if (ra.kind == StopKind::Sleep || ra.kind == StopKind::StopMode) {
            a->irq = b->irq = 0xFFF2;  // what a WAI waits for
            sa.ccr = sb.ccr = uint8_t(sa.ccr & ~ccr::kI);
        }
    }
    totals.add("cycles", sa.cycles);
    totals.add("device accesses", a->accesses.size());
    if (recorder) {
        totals.add("instructions recorded", recorder->instructions());
        totals.add("accesses recorded", recorder->accesses());
    }
    if (jit) {
        totals.add("blocks translated", jit->stats.blocks);
        totals.add("entries", jit->stats.entries);
        totals.add("steps in blocks", jit->stats.steps);
        totals.add("instructions outside", jit->stats.interpreted);
    }
    return std::nullopt;
}

constexpr std::string_view kEngines[] = {"block", "jit", "recorded", "broken"};

}  // namespace

int main(int argc, char** argv) {
    return common::run_engine_diff({.name = "hcs12_engine_diff",
                                    .engines = kEngines,
                                    .host_has_jit = hcs12::jit::host_supported(),
                                    .slices = 40,
                                    .run = run_case},
                                   argc, argv);
}
