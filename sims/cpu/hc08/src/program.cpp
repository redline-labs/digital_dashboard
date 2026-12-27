#include "hc08/program.h"

#include <algorithm>
#include <memory>

#include "hc08/disasm.h"
#include "hc08/fuse.h"
#include "hc08/interp.h"
#include "hc08/isa.h"
#include "hc08/lift.h"

namespace sim::hc08 {

Program::Program(const decompile::Language& language, const Image& image) : language_(language) {
    for (const ImageSegment& segment : image.segments) {
        for (size_t k = 0; k < segment.bytes.size() && segment.address + k < kSize; k++) {
            bytes_.at(segment.address + k) = segment.bytes[k];
            known_.set(segment.address + k);
        }
    }
}

bool Program::is_known(uint32_t address, uint32_t size) const {
    for (uint32_t k = 0; k < size; k++) {
        if (address + k >= kSize || !known_[address + k]) {
            return false;
        }
    }
    return true;
}

bool Program::read(uint32_t address, std::span<uint8_t> out) const {
    if (out.size() > kSize || !is_known(address, uint32_t(out.size()))) {
        return false;
    }
    std::copy_n(bytes_.begin() + address, out.size(), out.begin());
    return true;
}

bool Program::jumps_by_table(uint16_t function) {
    const auto [found, is_new] = by_table_.try_emplace(function, false);
    if (!is_new) {
        return found->second;
    }
    struct Memory {
        decltype(bytes_) bytes;
        uint8_t read(uint16_t a) const { return bytes.at(a); }
        void write(uint16_t a, uint8_t v) { bytes.at(a) = v; }
        static bool irq_pin() { return true; }
    };
    // A table that is nowhere in the program, and a case for each bit of the index
    constexpr uint16_t kTable = 0x0200;
    constexpr uint16_t kStack = 0x0480;
    constexpr unsigned kMostSteps = 40;
    for (const unsigned index : {0u, 1u, 2u, 4u, 8u, 16u, 32u, 64u}) {
        const auto memory = std::make_unique<Memory>(bytes_);
        CpuState s;
        s.sp = kStack;
        s.pc = kTable;
        s.a = uint8_t(index);
        const Interp d{*memory, s};
        d.call(function);
        const auto to = uint16_t(0xA55A ^ (index * 0x0101));
        d.store_word(uint16_t(kTable + 2 * index), to);
        for (unsigned k = 0; k < kMostSteps && s.pc != to; k++) {
            const Insn in = decode(s.pc, [&](uint16_t a) { return memory->read(a); });
            s.pc = uint16_t(s.pc + in.length);
            if (!perform(d, in)) {
                return false;
            }
        }
        if (s.pc != to || s.sp != kStack) {
            return false;
        }
    }
    return found->second = true;
}

decompile::Program::Instruction Program::instruction(uint32_t address) {
    if (address >= kSize) {
        return {};
    }
    std::array<Insn, fuse::kLongest> in{};
    std::array<uint16_t, fuse::kLongest> at{};
    for (uint32_t k = 0, pc = address; k < in.size(); k++) {
        const Insn one = decode(uint16_t(pc), [this](uint16_t a) { return fetch(a); });
        if (one.op == Op::Illegal || !is_known(pc, one.length)) {
            break;
        }
        at.at(k) = uint16_t(pc);
        in.at(k) = one;
        pc += one.length;
    }
    const Insn& first = in[0];
    if (first.op == Op::Illegal) {
        return {};
    }
    if (const auto fused = lift_fused(in)) {
        Instruction out{.length = 0, .text = {}, .meaning = fused->meaning};
        for (size_t k = 0; k < fused->instructions; k++) {
            out.length += in.at(k).length;
            out.text += (k == 0 ? "" : "; ") + disassemble(in.at(k), at.at(k));
        }
        return out;
    }
    Instruction out{.length = first.length, .text = disassemble(first, at[0]), .meaning = lift(at[0], first)};
    if (first.op == Op::Jsr && first.mode == Mode::Ext && jumps_by_table(first.word())) {
        pcode::Block jump;
        const auto next = uint16_t(at[0] + first.length);
        PcodeDomain d{jump, next};
        const auto offset = jump.make(pcode::OpCode::IntMult, 2, {d.widened(d.a()), d.constant<2>(2)});
        d.jump(d.load_word(jump.make(pcode::OpCode::IntAdd, 2, {offset, d.constant<2>(next)})));
        out.meaning = jump;
    }
    return out;
}

std::vector<uint32_t> jump_targets(const Program& program, uint16_t table, unsigned count) {
    constexpr uint8_t kJmp = 0xCC;
    std::vector<uint32_t> out;
    for (uint32_t k = 0; k < count; k++) {
        std::array<uint8_t, 3> jump{};
        if (program.read(table + 3 * k, jump) && jump[0] == kJmp) {
            out.push_back((uint32_t{jump[1]} << 8) | jump[2]);
        }
    }
    std::ranges::sort(out);
    const auto repeated = std::ranges::unique(out);
    out.erase(repeated.begin(), repeated.end());
    return out;
}

}  // namespace sim::hc08
