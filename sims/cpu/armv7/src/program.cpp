#include "armv7/program.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <set>

#include "armv7/isa.h"
#include "armv7/lift.h"

namespace sim::armv7 {

namespace {
constexpr uint32_t word_of(const std::array<uint8_t, 4>& b) {
    return b[0] | (uint32_t{b[1]} << 8) | (uint32_t{b[2]} << 16) | (uint32_t{b[3]} << 24);
}
// Where a load from beside the code is from
std::optional<uint32_t> literal_of(uint32_t address, const Insn& in) {
    const bool word = in.op == Op::Ldr && in.has(flag::kImm) && in.has(flag::kP) && !in.has(flag::kW);
    if (in.rn != 15 || !(word || in.op == Op::VLdr)) {
        return std::nullopt;
    }
    const uint32_t base = pc_read(address, in.has(flag::kThumb)) & ~3u;
    return in.has(flag::kU) ? base + in.imm : base - in.imm;
}

Insn decoded(const Program& program, uint32_t address, bool thumb) {
    std::array<uint8_t, 4> b{};
    if (!program.read(address, b)) {
        return {};
    }
    const uint32_t word = word_of(b);
    return thumb ? decode_thumb(uint16_t(word), uint16_t(word >> 16)) : decode_arm(word);
}

bool saves_registers(const Insn& in, bool thumb) {
    if (in.cond != 0xE || in.rn != 13 || !in.has(flag::kW) || !in.has(flag::kP) || in.has(flag::kU)) {
        return false;
    }
    // (of all 16-bit words too many are a Thumb PUSH)
    return (in.op == Op::Stm && (!thumb || (in.reglist & (1u << 14)) != 0)) ||
           (in.op == Op::Str && in.has(flag::kImm) && in.imm == 4 && (!thumb || in.rd == 14));
}

bool looks_like_a_function(const Program& program, uint32_t pointer) {
    constexpr int kBefore = 4;  // the constants that a compiler may load before it saves anything
    const bool thumb = (pointer & 1) != 0;
    uint32_t at = pointer & ~1u;
    if (at % (thumb ? 2 : 4) != 0) {
        return false;
    }
    for (int k = 0; k <= kBefore; k++) {
        const Insn in = decoded(program, at, thumb);
        if (saves_registers(in, thumb)) {
            return true;
        }
        const bool constant = in.op == Op::Movw || in.op == Op::Movt || (in.op == Op::Mov && in.has(flag::kImm));
        if (!constant || in.rd >= 13 || in.cond != 0xE) {
            return false;
        }
        at += in.length;
    }
    return false;
}
}  // namespace

std::vector<uint32_t> function_pointers(const Program& program, decompile::Range where) {
    std::set<uint32_t> candidates;
    const auto consider = [&](uint32_t pointer) {
        if (pointer >= where.first && pointer <= where.last) {
            candidates.insert(pointer);
        }
    };
    std::array<uint8_t, 4> b{};
    uint64_t end = where.first;  // of what can be read
    for (; end + 3 <= where.last && program.read(uint32_t(end), b); end += 4) {
        consider(word_of(b));
    }
    for (const bool thumb : {false, true}) {
        constexpr uint32_t kReach = 64;  // bytes from the one to the other
        struct Low {
            uint64_t at = 0;
            uint32_t value = 0;
        };
        std::array<std::optional<Low>, 16> low;
        for (uint64_t at = where.first; at + 4 <= end; at += thumb ? 2 : 4) {
            const Insn in = decoded(program, uint32_t(at), thumb);
            if (in.op == Op::Movw) {
                low[in.rd] = Low{at, in.imm};
            } else if (in.op == Op::Movt && low[in.rd] && at - low[in.rd]->at <= kReach) {
                consider((in.imm << 16) | low[in.rd]->value);
            }
        }
    }
    std::vector<uint32_t> out;
    std::ranges::copy_if(candidates, std::back_inserter(out),
                         [&](uint32_t p) { return looks_like_a_function(program, p); });
    return out;
}

bool Program::read(uint32_t address, std::span<uint8_t> out) const {
    const uint64_t from = uint64_t{address} - origin_;  // (below the origin: far beyond the end)
    if (from > bytes_->size() || out.size() > bytes_->size() - from) {
        return false;
    }
    std::copy_n(bytes_->begin() + ptrdiff_t(from), out.size(), out.begin());
    return true;
}

uint32_t Program::enter(uint32_t pointer) {
    thumb_.clear();
    it_.clear();
    enters_thumb_ = (pointer & 1) != 0;
    return code_at(pointer);
}

uint32_t Program::code_at(uint32_t pointer) {
    const uint32_t address = pointer & ~1u;
    thumb_.emplace(address, (pointer & 1) != 0);
    return address;
}

bool Program::is_thumb(uint32_t address) const {
    const auto after = thumb_.upper_bound(address);
    return after != thumb_.begin() ? std::prev(after)->second : enters_thumb_;
}

decompile::Program::Instruction Program::instruction(uint32_t address) {
    const bool thumb = is_thumb(address);
    std::array<uint8_t, 4> b{};
    if (address % (thumb ? 2 : 4) != 0 || !read(address, std::span(b).first(thumb ? 2 : 4))) {
        return {};
    }
    if (thumb && thumb_is_32bit(uint16_t(word_of(b))) && !read(address, b)) {
        return {};
    }
    const Insn in = thumb ? decode_thumb(uint16_t(word_of(b)), uint16_t(word_of(b) >> 16)) : decode_arm(word_of(b));
    if (in.op == Op::Undefined && !is_udf(in)) {
        return {};
    }
    const auto leads_to = [&](uint32_t to, bool there) { thumb_.emplace(to, there); };
    const uint32_t next = address + in.length;
    leads_to(address, thumb);
    Around around;
    if (in.op == Op::It) {
        // each step of its state is the condition of one more instruction, all of two or four bytes
        uint32_t at = next;
        for (uint32_t state = in.reglist; (state & 0xF) != 0;
             state = (state & 7) == 0 ? 0 : (state & 0xE0) | (state << 1 & 0x1F)) {
            it_[at] = uint8_t(state >> 4);
            std::array<uint8_t, 2> first{};
            at += read(at, first) && thumb_is_32bit(uint16_t(first[0] | first[1] << 8)) ? 4u : 2u;
        }
    } else if (const auto given = it_.find(address); thumb && given != it_.end()) {
        around.it = given->second;
    }
    if (const auto from = literal_of(address, in); from && read(*from, b)) {
        const uint32_t low = word_of(b);
        if (in.op == Op::Ldr && in.rd == 15) {
            leads_to(low & ~1u, (low & 1) != 0);
        }
        if (in.op == Op::Ldr || !in.has(flag::kDouble)) {
            around.literal = low;
        } else if (read(*from + 4, b)) {
            around.literal = uint64_t{word_of(b)} << 32 | low;
        }
    }
    const uint32_t to = pc_read(address, thumb) + in.imm;
    if (in.op == Op::B || in.op == Op::Bl || in.op == Op::Cbz || in.op == Op::Cbnz) {
        leads_to(to, thumb);
    } else if (in.op == Op::BlxImm) {
        leads_to((pc_read(address, thumb) & ~3u) + in.imm, !thumb);
    }
    return {.length = in.length, .text = disassemble(in, address), .meaning = lift(address, in, around)};
}

}  // namespace sim::armv7
