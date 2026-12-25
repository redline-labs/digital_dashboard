#include "c166/program.h"

#include <algorithm>
#include <array>

#include "c166/decode.h"

namespace sim::c166 {

namespace {
uint32_t after(uint32_t address, const Insn& in) {
    return (address & 0xFF'0000) | uint16_t(address + 2u * in.words);
}
}  // namespace

bool Program::read(uint32_t address, std::span<uint8_t> out) const {
    for (uint8_t& byte : out) {
        if (!read_(address++, byte)) {
            return false;
        }
    }
    return true;
}

decompile::Program::Instruction Program::instruction(uint32_t address) {
    const auto fetch = [this](uint32_t at) -> std::optional<Insn> {
        std::array<uint8_t, 4> bytes{};
        if (!read(at, std::span(bytes).first(2))) {
            return std::nullopt;
        }
        read(at + 2, std::span(bytes).last(2));  // (zeros, at the end of what there is)
        const Insn in = decode(at, uint16_t(bytes[0] | (bytes[1] << 8)), uint16_t(bytes[2] | (bytes[3] << 8)));
        return in.op == Op::Illegal ? std::nullopt : std::optional(in);
    };
    const auto in = fetch(address);
    if (!in) {
        return {};
    }
    const auto known = covered_.find(address);
    const LiftContext& context = known != covered_.end() ? known->second : context_;
    if (in->op == Op::Ext) {
        LiftContext inside = context_;
        inside.ext = in->ext;
        inside.ext_regs = in->ext_regs;
        if (in->b.mode == Mode::Imm) {
            inside.ext_value = in->b.v;
        }
        uint32_t at = after(address, *in);
        for (unsigned k = 0; k < in->aux; k++) {
            const auto next = fetch(at);
            if (!next) {
                break;
            }
            covered_[at] = inside;
            at = after(at, *next);
        }
    }
    return {.length = 2u * in->words, .text = disassemble(*in, context.ext_regs), .meaning = lift(address, *in, context)};
}

std::vector<uint32_t> vector_targets(const Program& program, uint32_t table) {
    std::vector<uint32_t> out;
    for (uint32_t k = 0; k < 128; k++) {
        std::array<uint8_t, 4> b{};
        const uint32_t at = table + 4 * k;
        if (!program.read(at, b)) {
            break;
        }
        const Insn in = decode(at, uint16_t(b[0] | (b[1] << 8)), uint16_t(b[2] | (b[3] << 8)));
        if (in.op == Op::Jmps) {
            out.push_back(uint32_t{in.segment} << 16 | in.target);
        }
    }
    std::ranges::sort(out);
    const auto repeated = std::ranges::unique(out);
    out.erase(repeated.begin(), repeated.end());
    return out;
}

}  // namespace sim::c166
