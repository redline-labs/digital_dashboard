#include "e200/program.h"

#include <algorithm>
#include <array>
#include <optional>

#include "e200/decode.h"
#include "e200/lift.h"

namespace sim::e200 {

namespace {
constexpr uint32_t word_of(const std::array<uint8_t, 4>& b) {
    return (uint32_t{b[0]} << 24) | (uint32_t{b[1]} << 16) | (uint32_t{b[2]} << 8) | b[3];
}
}  // namespace

bool Program::read(uint32_t address, std::span<uint8_t> out) const {
    const uint64_t from = uint64_t{address} - origin_;  // (below the origin: far beyond the end)
    if (from > bytes_.size() || out.size() > bytes_.size() - from) {
        return false;
    }
    std::copy_n(bytes_.begin() + ptrdiff_t(from), out.size(), out.begin());
    return true;
}

decompile::Program::Instruction Program::instruction(uint32_t address) {
    std::array<uint8_t, 4> b{};
    if (address % 4 != 0 || !read(address, b)) {
        return {};
    }
    const Insn in = decode(word_of(b));
    if (in.op == Op::Illegal) {
        return {};
    }
    return {.length = 4, .text = disassemble(in, address), .meaning = lift(address, in)};
}

std::vector<uint32_t> interrupt_handlers(Program& program, decompile::Range code) {
    std::array<std::optional<uint32_t>, 32> known;
    std::optional<uint32_t> prefix;
    std::vector<uint32_t> offsets;
    for (uint64_t at = code.first; at + 3 <= code.last; at += 4) {
        std::array<uint8_t, 4> b{};
        if (!program.read(uint32_t(at), b)) {
            break;
        }
        const Insn in = decode(word_of(b));
        const std::optional<uint32_t> before = known[in.d];
        const auto plus = [](std::optional<uint32_t> v, uint32_t by) { return v ? std::optional(*v + by) : v; };
        const auto with = [](std::optional<uint32_t> v, uint32_t bits) { return v ? std::optional(*v | bits) : v; };
        const auto base = in.a == 0 ? std::optional(0u) : known[in.a];
        if (in.op == Op::Mtspr) {
            if (in.spr == spr::kIvpr) {
                prefix = before;
            } else if (before && ((in.spr >= spr::kIvor0 && in.spr <= spr::kIvor15) ||
                                  (in.spr >= spr::kIvor32 && in.spr <= spr::kIvor34))) {
                offsets.push_back(*before);
            }
        } else if (in.op == Op::Addi) {
            known[in.d] = plus(base, uint32_t(in.imm));
        } else if (in.op == Op::Addis) {
            known[in.d] = plus(base, uint32_t(in.imm) << 16);
        } else if (in.op == Op::Ori) {
            known[in.a] = with(before, uint32_t(in.imm));
        } else if (in.op == Op::Oris) {
            known[in.a] = with(before, uint32_t(in.imm) << 16);
        } else if (ends_block(in)) {
            known.fill(std::nullopt);  // what comes next may be reached from elsewhere
        } else {
            known[in.d] = known[in.a] = std::nullopt;  // one of them is what it writes, if it writes any
        }
    }
    std::vector<uint32_t> out;
    for (const uint32_t offset : offsets) {
        const uint32_t handler = (prefix.value_or(0) & 0xFFFF0000) | (offset & 0xFFF0);
        if (prefix && program.instruction(handler).length != 0) {
            out.push_back(handler);
        }
    }
    std::ranges::sort(out);
    const auto repeated = std::ranges::unique(out);
    out.erase(repeated.begin(), repeated.end());
    return out;
}

}  // namespace sim::e200
