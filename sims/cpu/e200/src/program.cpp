#include "e200/program.h"

#include <algorithm>
#include <array>

#include "e200/decode.h"
#include "e200/lift.h"

namespace sim::e200 {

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
    const Insn in = decode((uint32_t{b[0]} << 24) | (uint32_t{b[1]} << 16) | (uint32_t{b[2]} << 8) | b[3]);
    if (in.op == Op::Illegal) {
        return {};
    }
    return {.length = 4, .text = disassemble(in, address), .meaning = lift(address, in)};
}

}  // namespace sim::e200
