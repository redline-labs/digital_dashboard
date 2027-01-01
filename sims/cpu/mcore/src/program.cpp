#include "mcore/program.h"

#include <algorithm>
#include <array>
#include <optional>

#include "mcore/cpu_state.h"
#include "mcore/decode.h"
#include "mcore/lift.h"

namespace sim::mcore {

namespace {
std::optional<uint32_t> word_at(const Program& program, uint32_t address) {
    std::array<uint8_t, 4> b{};
    if (!program.read(address, b)) {
        return std::nullopt;
    }
    return (uint32_t{b[0]} << 24) | (uint32_t{b[1]} << 16) | (uint32_t{b[2]} << 8) | b[3];
}
}  // namespace

bool Program::read(uint32_t address, std::span<uint8_t> out) const {
    const uint64_t from = uint64_t{address} - origin_;  // (below the origin: far beyond the end)
    if (from > bytes_->size() || out.size() > bytes_->size() - from) {
        return false;
    }
    std::copy_n(bytes_->begin() + ptrdiff_t(from), out.size(), out.begin());
    return true;
}

decompile::Program::Instruction Program::instruction(uint32_t address) {
    std::array<uint8_t, 2> b{};
    if (address % kInstructionSize != 0 || !read(address, b)) {
        return {};
    }
    const auto word = uint16_t((b[0] << 8) | b[1]);
    const Insn in = decode(word, address);
    const bool has_literal = in.op == Op::Lrw || in.op == Op::Jmpi || in.op == Op::Jsri;
    std::optional<pcode::Block> meaning = lift(address, in, has_literal ? word_at(*this, in.imm) : std::nullopt);
    if (!meaning) {
        return {};
    }
    return {.length = kInstructionSize, .text = disassemble(word, address), .meaning = std::move(meaning)};
}

std::vector<uint32_t> exception_handlers(Program& program, uint32_t table) {
    std::vector<uint32_t> out;
    for (uint32_t n = 0; n < vector::kEndExternal; ++n) {
        const std::optional<uint32_t> entry = word_at(program, table + 4 * n);
        if (entry && program.instruction(*entry & ~1u).length != 0) {
            out.push_back(*entry & ~1u);
        }
    }
    std::ranges::sort(out);
    const auto repeated = std::ranges::unique(out);
    out.erase(repeated.begin(), repeated.end());
    return out;
}

}  // namespace sim::mcore
